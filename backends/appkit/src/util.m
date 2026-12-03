/* util.rs: conversions between core values and Cocoa ones. */
#import "appkit.h"

CGFloat pab_finite(float value) { return isfinite(value) ? (CGFloat)value : 0.0; }

CGPoint cg_point(pam_desktop_point point) { return CGPointMake(pab_finite(point.x), pab_finite(point.y)); }

CGSize cg_size(pam_desktop_size size)
{
    return CGSizeMake(pab_finite(fmaxf(size.width, 0.0f)), pab_finite(fmaxf(size.height, 0.0f)));
}

CGRect cg_rect(pam_desktop_rect rect)
{
    CGRect out;
    out.origin = cg_point((pam_desktop_point){rect.x, rect.y});
    out.size = cg_size((pam_desktop_size){rect.width, rect.height});
    return out;
}

pam_desktop_point pab_point(CGPoint point) { return (pam_desktop_point){(float)point.x, (float)point.y}; }

pam_desktop_size pab_size(CGSize size) { return (pam_desktop_size){(float)size.width, (float)size.height}; }

void pab_color_f(pam_desktop_color color, CGFloat out[4])
{
    out[0] = (CGFloat)((float)color.r / 255.0f);
    out[1] = (CGFloat)((float)color.g / 255.0f);
    out[2] = (CGFloat)((float)color.b / 255.0f);
    out[3] = (CGFloat)((float)color.a / 255.0f);
}

CGColorRef cg_color(pam_desktop_color color)
{
    CGFloat f[4];
    pab_color_f(color, f);
    return CGColorCreateSRGB(f[0], f[1], f[2], f[3]);
}

NSColor *ns_color(pam_desktop_color color)
{
    CGFloat f[4];
    pab_color_f(color, f);
    return [NSColor colorWithSRGBRed:f[0] green:f[1] blue:f[2] alpha:f[3]];
}

NSString *ns_string(pam_desktop_str text)
{
    if (!text.ptr || !text.len)
        return @"";
    NSString *s = [[NSString alloc] initWithBytes:text.ptr length:text.len encoding:NSUTF8StringEncoding];
    return s ?: @"";
}

NSString *ns_cstring(const char *text) { return text ? (ns_string((pam_desktop_str){text, strlen(text)})) : @""; }

pam_desktop_str pab_str(NSString *text)
{
    if (!text)
        return (pam_desktop_str){"", 0};
    const char *utf8 = text.UTF8String;
    if (!utf8)
        return (pam_desktop_str){"", 0};
    return (pam_desktop_str){utf8, strlen(utf8)};
}

size_t utf16_len(pam_desktop_str text)
{
    size_t n = 0;
    const unsigned char *p = (const unsigned char *)text.ptr;
    for (size_t i = 0; i < text.len; i++) {
        unsigned char c = p[i];
        if ((c & 0xC0) != 0x80)
            n += c >= 0xF0 ? 2 : 1;
    }
    return n;
}

bool pab_str_eq(pam_desktop_str a, pam_desktop_str b)
{
    return a.len == b.len && (a.len == 0 || memcmp(a.ptr, b.ptr, a.len) == 0);
}

bool border_is_visible(const pam_desktop_border *border)
{
    for (int i = 0; i < 4; i++)
        if (border->widths[i] > 0 && !color_is_transparent(border->colors[i]))
            return true;
    return false;
}

bool border_is_uniform(const pam_desktop_border *border)
{
    for (int i = 1; i < 4; i++)
        if (border->widths[i] != border->widths[0] || !color_eq(border->colors[i], border->colors[0]))
            return false;
    return true;
}

bool border_has_width(const pam_desktop_border *border)
{
    for (int i = 0; i < 4; i++)
        if (border->widths[i] > 0)
            return true;
    return false;
}

pam_desktop_rect rect_outset(pam_desktop_rect rect, float amount)
{
    return (pam_desktop_rect){rect.x - amount, rect.y - amount, fmaxf(rect.width + 2 * amount, 0.0f),
                              fmaxf(rect.height + 2 * amount, 0.0f)};
}

bool text_block_is_empty(const pam_desktop_text_block *block)
{
    for (size_t i = 0; i < block->run_count; i++)
        if (block->runs[i].text.len)
            return false;
    return true;
}

char *text_block_plain_text(const pam_desktop_text_block *block, size_t *len)
{
    size_t total = 0;
    for (size_t i = 0; i < block->run_count; i++)
        total += block->runs[i].text.len;
    char *out = malloc(total + 1);
    size_t at = 0;
    for (size_t i = 0; i < block->run_count; i++) {
        if (block->runs[i].text.len)
            memcpy(out + at, block->runs[i].text.ptr, block->runs[i].text.len);
        at += block->runs[i].text.len;
    }
    out[at] = 0;
    if (len)
        *len = at;
    return out;
}
