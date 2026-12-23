#include "menu_memcard_image.h"
#include "menu_memcard_screen.h"

MemcardImageNode *g_MemcardFreeImageNodes, *g_MemcardPendingNodeTail, *g_MemcardPendingNodeHead;
MemcardImageNode *g_MemcardActiveNodeHead, *g_MemcardActiveNodeTail;
MemcardImageNode g_MemcardImageNodePool[8];

typedef void (*MemcardNodeStep)(MemcardImageNode *node);

typedef void (*MemcardNodeDraw)(MemcardImageNode *node, u8 *destination, s32 padding, s32 stride);

/* Background pixels follow the 20-byte image header (24-bit, 320 words per row). */
typedef struct MemcardBackground {
    u8 header[0x14];
    u32 pixels[1];
} MemcardBackground;

/*
 * Step every image node, restore the background under the area the nodes
 * cover now or covered last frame, then let each node draw itself into it.
 */
#ifdef PE_PS5
/* Original small serif lettering. Rows are drawn into the title's RGB24
 * dirty rectangle after the cursor, with an independent contrast keyline. */
static const struct TitleGlyph { char c; unsigned char bits[11]; } titleFace[] = {
    {'E',{127,49,48,50,62,50,48,48,48,49,127}},
    {'X',{119,34,54,20,28,8,28,20,54,34,119}},
    {'G',{30,51,97,96,96,111,99,99,99,51,30}},
    {'N',{103,98,114,114,90,90,78,78,70,70,114}},
    {'C',{30,51,97,96,96,96,96,96,97,51,30}},
    {'T',{127,89,24,24,24,24,24,24,24,24,60}},
    {'a',{0,0,0,60,102,6,62,102,102,102,59}},
    {'e',{0,0,0,60,102,102,126,96,96,98,60}},
    {'m',{0,0,0,118,107,107,107,107,107,107,107}},
    {'w',{0,0,0,119,99,107,107,107,107,62,54}},
    {'o',{0,0,0,60,102,102,102,102,102,102,60}},
    {'n',{0,0,0,92,102,102,102,102,102,102,103}},
    {'t',{0,16,48,124,48,48,48,48,48,50,28}},
    {'i',{24,24,0,56,24,24,24,24,24,24,60}},
    {'u',{0,0,0,102,102,102,102,102,102,102,59}},
    {'r',{0,0,0,110,51,48,48,48,48,48,120}},
    {'l',{56,24,24,24,24,24,24,24,24,24,60}},
};

static int TitleAdvance(char c) {
    return c == ' ' ? 5 : (c == 'i' || c == 'l') ? 6 : 8;
}

static int TitleLabel(const MemcardImageNode *node, u8 *dst, int pitch) {
    static const char *const labels[] = {"New Game","Continue","Tutorial","EX Game"};
    if (node->kind < 3 || node->kind > 6 || node->height < 15 ||
        (node->kind == 6 && node->targetY != 84)) return 0;
    const char *text = labels[node->kind - 3];
    int width = 0;
    for (const char *p = text; *p; ++p) width += TitleAdvance(*p);
    if (width + 2 > node->width || pitch < node->width * 3) return 0;
    if (node->intensity <= 0) return 1;
    unsigned char mask[13][66] = {{0}};
    int x = 1;
    for (; *text; x += TitleAdvance(*text++)) {
        for (unsigned g = 0; g < sizeof titleFace / sizeof titleFace[0]; ++g) {
            if (titleFace[g].c != *text) continue;
            for (int y = 0; y < 11; ++y)
                for (int i = 0; i < 7; ++i)
                    if (titleFace[g].bits[y] & (64 >> i)) {
                        int px = x + i - (TitleAdvance(*text) == 6);
                        for (int j = y; j <= y+2; ++j)
                            for (int k = px-1; k <= px+1; ++k)
                                if (!mask[j][k]) mask[j][k] = 1;
                        mask[y+1][px] = 2;
                    }
            break;
        }
    }
    const int fade = node->intensity > 256 ? 256 : node->intensity;
    dst += ((node->height - 13) / 2) * pitch + ((node->width - width - 2) / 2) * 3;
    for (int y = 0; y < 13; ++y) {
        for (int i = 0; i < width+2; ++i) {
            int coverage = mask[y][i];
            if (!coverage) continue;
            int alpha = coverage == 2 ? fade : fade * 7 / 8;
            for (int c = 0; c < 3; ++c) {
                u8 *p = dst + y*pitch + 3*i + c;
                int ink = coverage == 2 ? 255 - 4*c : 8 + 5*c;
                *p = (*p * (256-alpha) + ink * alpha + 128) >> 8;
            }
        }
    }
    return 1;
}
#endif

void MenuCard_RedrawImageNodes(void) {
    MemcardImageNode *node;
    MemcardScreenBuffer *screen;
    MemcardBackground *background;
    MemcardNodeStep step;
    MemcardNodeDraw draw;
    RECT area;
    u32 *source;
    u32 *destination;
    s32 left;
    s32 top;
    s32 right;
    s32 bottom;
    s32 edge;
    s32 lower;
    s32 x;
    s32 offset;
    s32 skip;
    s32 width;
    s32 height;
    s32 y;
    s32 words;
    s32 row;
    s32 column;

    top = 0x7FFF;
    left = 0x7FFF;
    bottom = 0;
    right = 0;
    for (node = (g_MemcardActiveNodeHead); node != 0; node = node->next) {
        step = node->draw;
        if (step != 0) {
            step(node);
        }
        if (node->x < left) {
            left = node->x;
        }
        if (node->y < top) {
            top = node->y;
        }
        if (right < node->x + node->width) {
            right = node->x + node->width;
        }
        if (bottom < node->y + node->height) {
            bottom = node->y + node->height;
        }
    }

    screen = g_MemcardCurrentScreen;
    if (screen->dirty.w > 0) {
        x = left;
        if (screen->dirty.x < left) {
            x = screen->dirty.x;
        }
        area.x = x;
        y = top;
        if (screen->dirty.y < top) {
            y = screen->dirty.y;
        }
        area.y = y;
        edge = right;
        if (right < screen->dirty.x + screen->dirty.w) {
            edge = screen->dirty.x + screen->dirty.w;
        }
        area.w = edge - x;
        lower = bottom;
        if (bottom < screen->dirty.y + screen->dirty.h) {
            lower = screen->dirty.y + screen->dirty.h;
        }
        area.h = lower - y;
    } else {
        area.w = right - left;
        area.x = left;
        area.y = top;
        area.h = bottom - top;
    }

    if ((width = area.w) > 0 && (height = area.h) > 0) {
        background = (MemcardBackground *)&g_MemcardImageBundle[g_MemcardImageOffsets[0]];
        source = &background->pixels[((area.y - (PE_JAPAN ? 19 : 20)) * 320 + area.x) * 3 / 4];
        destination = (u32 *)g_MemcardCurrentScreen->overlayImage;
        words = width * 3 / 4;
        for (row = 0; row < height; row++) {
            for (column = 0; column < words; column++) {
                *destination++ = *source++;
            }
            source += 240 - words;
        }
        for (node = (g_MemcardActiveNodeHead); node != 0; node = node->next) {
            draw = node->update;
            if (draw != 0) {
                offset = area.w * (node->y - area.y) + (node->x - area.x);
                skip = area.w - node->width;
#ifdef PE_PS5
                if (g_GameRegion == PE_REGION_USA &&
                    TitleLabel(node, g_MemcardCurrentScreen->overlayImage + (offset * 3 / 4) * 4, area.w * 3))
                    continue;
#endif
                draw(node, g_MemcardCurrentScreen->overlayImage + (offset * 3 / 4) * 4, skip * 3 / 4,
                     area.w * 3 / 4);
            }
        }
    }

    {
        MemcardScreenBuffer *current = g_MemcardCurrentScreen;

        current->dirty.w = right - left;
        current->dirty.x = left;
        current->dirty.y = top;
        current->dirty.h = bottom - top;
        current->overlay = area;
    }
}

void MenuCard_BlendImage(MemcardImageNode *node, u8 *destination, s32 padding, s32 stride) {
    (void)stride;
    s32 width = node->width;
    s32 intensity = node->intensity;
    s32 words;
    s32 row;
    u8 *source;
    s32 height;
    s32 column;
    width = (width << 1) + width;
    if (width < 0) width += 3;
    words = width >> 2;

    {
        MemcardImage *image = node->image;
        height = node->height;
        source = (u8 *)image + 20;
    }
    for (row = 0; row < height; row++) {
        for (column = 0; column < words; column++) {
            if (*(u32 *)source) {
                {
                    u8 *target = destination;
                    s32 old;
                    s32 input = *source;
                    s32 product;
                    s32 value;

                    product = input * intensity;
                    source++;
                    old = *destination;
                    input = product >> 8;
                    value = input;
                    destination++;
                    if (value < old) value = old;
                    *target = value;
                }
                {
                    u8 *target;
                    s32 old;
                    s32 input = *source;
                    s32 product;
                    s32 value;

                    product = input * intensity;
                    source++;

                    target = destination;
                    old = *destination;
                    input = product >> 8;
                    value = input;
                    destination++;
                    if (value < old) value = old;
                    *target = value;
                }
                {
                    u8 *target;
                    s32 old;
                    s32 input = *source;
                    s32 product;
                    s32 value;

                    product = input * intensity;
                    source++;

                    target = destination;
                    old = *destination;
                    input = product >> 8;
                    value = input;
                    destination++;
                    if (value < old) value = old;
                    *target = value;
                }
                {
                    u8 *target;
                    s32 old;
                    s32 input = *source;
                    s32 product;

                    product = input * intensity;
                    source++;

                    target = destination;
                    old = *destination;
                    width = product >> 8;
                    destination++;
                    if (width < old) width = old;
                    *target = width;
                }
            } else { source += 4; destination += 4; }
        }
        destination += padding * 4;
    }
}

void MenuCard_BlendRotatedImage(MemcardImageNode *node, u8 *destination, s32 padding, s32 stride) {
    u8 *out = destination;
    s32 progress = node->targetY;
    MemcardImage *image = node->image;
    u8 *source;
    s32 intensity = node->intensity;
    s32 limit = progress + 24;
    s32 row;
    s32 columns;
    s32 column;
    s32 product;
    s32 eightyFour;
    source = (u8 *)image + 20;
    if (60 - progress >= 0) {
        s32 offset;
        product = stride * (60 - progress);
        offset = product << 2;
        out += offset;
    }
    for (row = 0; row < 24; row++, limit--) {
        columns = 84;
        if (limit < 85) columns = limit;
        for (column = 0; column < columns; column++) {
            {
                s32 input = *source++;
                u8 *target = out;
                s32 old = *out;
                s32 value;
                product = input * intensity;
                input = product >> 8;
                value = input;
                out++;
                if (value < old) value = old;
                *target = value;
            }
            {
                s32 input = *source++;
                u8 *target = out;
                s32 old = *out;
                s32 value;
                product = input * intensity;
                input = product >> 8;
                value = input;
                out++;
                if (value < old) value = old;
                *target = value;
            }
            {
                s32 input = *source++;
                u8 *target = out;
                s32 old = *out;
                s32 value;
                product = input * intensity;
                input = product >> 8;
                value = input;
                out++;
                if (value < old) value = old;
                *target = value;
            }
        }
        eightyFour = 84;
        {
            s32 skip = eightyFour - columns;
            source += skip * 3;
            out += padding * 4 + skip * 3;
        }
    }
    image = node->image;
    source = (u8 *)image + 0x17B1;
    {
        s32 offset = (progress << 1) + progress;
        out = destination + offset;
    }
    {
        s32 count = eightyFour - progress;
        row = 0;
        if (count > 0) {
            s32 remaining;
            columns = count;
            remaining = 84;
            do {
                u8 *in = source;
                u8 *dst = out;
                for (column = 0; (remaining - progress < 25 ? column < remaining - progress : column < 24); column++) {
                    {
                        s32 input = in[0];
                        u8 *target = dst;
                        s32 old = *dst;
                        s32 value;
                        product = input * intensity;
                        input = product >> 8;
                        value = input;
                        dst++;
                        if (value < old) value = old;
                        *target = value;
                    }
                    {
                        s32 input = in[1];
                        u8 *target = dst;
                        s32 old = *dst;
                        s32 value;
                        product = input * intensity;
                        input = product >> 8;
                        value = input;
                        dst++;
                        if (value < old) value = old;
                        *target = value;
                    }
                    {
                        s32 input = in[2];
                        u8 *target = dst;
                        s32 old;
                        s32 value;
                        product = input * intensity;
                        old = *dst;
                        value = product >> 8;
                        dst = target + 1;
                        if (value < old) value = old;
                        *target = value;
                    }
                    in -= 252;
                }
                source -= 3;
                out += stride * 4;
                row++; remaining--;
            } while (row < columns);
        }
    }
}

MemcardImageNode *MenuCard_CreateImageNode(s32 kind) {
    MemcardImageNode *node = g_MemcardFreeImageNodes;
    MemcardImageNode *tail = g_MemcardPendingNodeTail;
    MemcardImage *imageData;
    MemcardImagePreset *preset;
    if (!node || kind < 0 || kind >= 8) return NULL;
    preset = &g_MemcardImagePresets[kind];
    g_MemcardFreeImageNodes = node->next;
    node->next = 0;
    if (tail) { tail->next = node; g_MemcardPendingNodeTail = node; }
    else { g_MemcardPendingNodeTail = node; g_MemcardPendingNodeHead = node; }
    node->draw = 0; node->update = 0; node->field14 = 0; node->image = 0;
    node->x = 0; node->y = 0; node->width = 0; node->height = 0;
    node->intensity = 0; node->targetY = 0; node->stepY = 0;
    node->parameter = 0; node->kind = 0; node->freePending = 0;
    imageData = (MemcardImage *)(g_MemcardImageBundle + g_MemcardImageOffsets[kind]);
    node->kind = kind;
    node->image = imageData;
    {
        MemcardImage *image = node->image;
        node->x = preset->x; node->y = preset->y;
        node->width = image->width * 2 / 3;
        node->height = node->image->height;
    }
    {
        s32 y = node->y;
        s32 parameter;
        parameter = preset->parameter;
        node->draw = MenuCard_UpdateFadeCounter; node->update = MenuCard_BlendImage;
        node->targetY = y; node->parameter = parameter;
    }
    node->stepY = -16;
    return node;
}

void MenuCard_CreateFixedImageNode(void) {
    s32 kind;
    MemcardImageNode *node = g_MemcardFreeImageNodes;
    if (!node) return;
    MemcardImageNode *tail;
    MemcardImage *imageData;
    MemcardImagePreset *preset;
    {
        MemcardImageNode *next = node->next;
        kind = 4;
        g_MemcardFreeImageNodes = next;
    }
    tail = g_MemcardPendingNodeTail;
    preset = &g_MemcardImagePresets[4];
    node->next = 0;
    if (tail) { tail->next = node; g_MemcardPendingNodeTail = node; }
    else { g_MemcardPendingNodeTail = node; g_MemcardPendingNodeHead = node; }
    node->draw = 0; node->update = 0; node->field14 = 0; node->image = 0;
    node->x = 0; node->y = 0; node->width = 0; node->height = 0;
    node->intensity = 0; node->targetY = 0; node->stepY = 0;
    node->parameter = 0; node->kind = 0; node->freePending = 0;
    imageData = (MemcardImage *)(g_MemcardImageBundle + g_MemcardImageOffsets[4]);
    node->kind = kind;
    node->image = imageData;
    {
        MemcardImage *image = node->image;
        node->x = preset->x; node->y = preset->y;
        node->width = image->width * 2 / 3;
        image = node->image;
        node->height = image->height;
    }
    {
        s32 parameter = preset->parameter;
        node->draw = MenuCard_AdvanceFade;
        node->update = MenuCard_BlendImage;
        node->parameter = parameter;
    }
}

void MenuCard_CreateImageGroup(void) {
    unsigned available = 0;
    for (MemcardImageNode *free = g_MemcardFreeImageNodes; free && available < 5; free = free->next)
        ++available;
    if (available < 5) return;
    {
        s32 kind;
        MemcardImageNode *node = g_MemcardFreeImageNodes;
        MemcardImageNode *tail;
        MemcardImage *imageData;
        MemcardImagePreset *preset;
        {
            MemcardImageNode *next = node->next;
            kind = 7;
            g_MemcardFreeImageNodes = next;
        }
        tail = g_MemcardPendingNodeTail;
        preset = &g_MemcardImagePresets[7];
        node->next = 0;
        if (tail) { tail->next = node; g_MemcardPendingNodeTail = node; }
        else { g_MemcardPendingNodeTail = node; g_MemcardPendingNodeHead = node; }
        node->draw = 0; node->update = 0; node->field14 = 0; node->image = 0;
        node->x = 0; node->y = 0; node->width = 0; node->height = 0;
        node->intensity = 0; node->targetY = 0; node->stepY = 0;
        node->parameter = 0; node->kind = 0; node->freePending = 0;
        imageData = (MemcardImage *)(g_MemcardImageBundle + g_MemcardImageOffsets[7]);
        node->kind = kind;
        node->image = imageData;
        {
            MemcardImage *image = node->image;
            node->x = preset->x; node->y = preset->y;
            node->width = image->width * 2 / 3;
            image = node->image;
            node->height = image->height;
        }
        {
            s32 parameter = preset->parameter;
            node->update = MenuCard_BlendImage;
            node->parameter = parameter;
        }
    }
    MenuCard_CreateImageNode(3);
    MenuCard_CreateFixedImageNode();
    MenuCard_CreateImageNode(5)->field14 = MenuCard_InitFadeForNode;
    {
        s32 kind;
        MemcardImageNode *node = g_MemcardFreeImageNodes;
        MemcardImageNode *tail;
        MemcardImage *imageData;
        MemcardImagePreset *preset;
        {
            MemcardImageNode *next = node->next;
            kind = 6;
            g_MemcardFreeImageNodes = next;
        }
        tail = g_MemcardPendingNodeTail;
        preset = &g_MemcardImagePresets[6];
        node->next = 0;
        if (tail) { tail->next = node; g_MemcardPendingNodeTail = node; }
        else { g_MemcardPendingNodeTail = node; g_MemcardPendingNodeHead = node; }
        node->draw = 0; node->update = 0; node->field14 = 0; node->image = 0;
        node->x = 0; node->y = 0; node->width = 0; node->height = 0;
        node->intensity = 0; node->targetY = 0; node->stepY = 0;
        node->parameter = 0; node->kind = 0; node->freePending = 0;
        imageData = (MemcardImage *)(g_MemcardImageBundle + g_MemcardImageOffsets[6]);
        node->kind = kind;
        node->image = imageData;
        {
            MemcardImage *image = node->image;
            node->x = preset->x; node->y = preset->y;
            node->width = image->width * 2 / 3;
            image = node->image;
            node->height = image->height;
        }
        {
            s32 parameter = preset->parameter;
            node->draw = MenuCard_UpdateFadeDisplay;
            node->update = MenuCard_BlendRotatedImage;
            node->parameter = parameter;
        }
    }
}
