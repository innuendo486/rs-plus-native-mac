/* Windows' dialogs for opening and saving a file, for the Workshop, as the Mac's. */
#import <AppKit/AppKit.h>
#import "pc_draw.h"
#include "pc_ui.h"
#if !PC_GAME

NSString *pc_mac_path(uint64_t s);                              /* pc_window.m */
uint64_t pc_path16(NSString *path, uint16_t *out, size_t max);

/* In an Obj: xml holds what was set (a dictionary) or what was chosen (an array of paths), options the flags,
   effect 1 for saving. */
#define SET(o) ((__bridge NSMutableDictionary *)(o)->xml)
#define PATHS(o) ((__bridge NSArray *)(o)->xml)
static NSString *str(uint64_t s) { if (!s) return @""; const unichar *u = (const unichar *)(uintptr_t)s; NSUInteger n = 0; while (u[n]) n++; return [NSString stringWithCharacters:u length:n]; }
static uint64_t give(NSString *s, int path) {                   /* freed by the program with CoTaskMemFree */
    size_t n = path ? pc_path16(s, NULL, 0) : s.length;
    uint16_t *out = calloc(n + 1, 2);
    if (path) pc_path16(s, out, n + 1); else [s getCharacters:out range:NSMakeRange(0, n)];
    return VA(out);
}
static Obj *item(NSString *path) { Obj *i = draw_new(K_ITEM); i->xml = (void *)CFBridgingRetain(@[path]); return i; }

FN(g_Types) {
    ME;                                                         /* (count, pairs of name and "*.a;*.b") */
    NSMutableArray *all = [NSMutableArray new];
    int any = 0;
    for (uint32_t i = 0; i < (uint32_t)c->rdx; i++)
        for (NSString *p in [str(R64(c->r8 + 16 * i + 8)) componentsSeparatedByString:@";"]) {
            NSString *e = [p stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet].pathExtension;
            if ([e isEqual:@"*"] || !e.length) any = 1; else [all addObject:e];
        }
    SET(o)[@"types"] = any ? @[] : all;
    if (any && all.count) SET(o)[@"first"] = all[0];
    OK;
}
FN(g_Ok) { ME; OK; }
FN(g_Index) { ME; W32(c->rdx, 1); OK; }
FN(g_SetOptions) { ME; o->options = (int)c->rdx; OK; }
FN(g_GetOptions) { ME; W32(c->rdx, (uint32_t)o->options); OK; }
FN(g_SetText) { ME; SET(o)[(__bridge NSString *)ud] = str(c->rdx); OK; }
FN(g_Folder) { ME; Obj *i = O(1); if (i && i->kind == K_ITEM) SET(o)[@"folder"] = PATHS(i)[0]; OK; }
FN(g_GetName) { ME; NSString *p = [SET(o)[@"chosen"] firstObject]; W64(c->rdx, give(p ? p.lastPathComponent : SET(o)[@"name"] ?: @"", 0)); OK; }
FN(g_Show) {
    ME;
    NSMutableDictionary *set = SET(o);
    __block NSArray *chosen = nil;
    pc_ui_sync(^{
        NSSavePanel *p = o->effect ? [NSSavePanel savePanel] : [NSOpenPanel openPanel];
        NSArray *types = set[@"types"];
        if (!o->effect) {
            NSOpenPanel *q = (NSOpenPanel *)p;
            q.canChooseDirectories = (o->options & 0x20) != 0;
            q.canChooseFiles = !q.canChooseDirectories;
            q.allowsMultipleSelection = (o->options & 0x200) != 0;
        }
        else if ([set[@"name"] length]) p.nameFieldStringValue = set[@"name"];
        if (!types.count && o->effect && [set[@"extension"] length]) types = @[set[@"extension"]];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        if (types.count) p.allowedFileTypes = types;
#pragma clang diagnostic pop
        if ([set[@"title"] length]) p.message = set[@"title"];
        if ([set[@"button"] length]) p.prompt = set[@"button"];
        if (set[@"folder"]) p.directoryURL = [NSURL fileURLWithPath:set[@"folder"]];
        fprintf(stderr, "[dialog] shown\n");
        if ([p runModal] == NSModalResponseOK) chosen = o->effect ? @[p.URL.path] : [((NSOpenPanel *)p).URLs valueForKey:@"path"];
    });
    fprintf(stderr, "[dialog] %s, %lu kinds of file: %lu chosen\n", o->effect ? "save" : "open", (unsigned long)[set[@"types"] count], (unsigned long)chosen.count);
    if (chosen.count) set[@"chosen"] = chosen; else [set removeObjectForKey:@"chosen"];
    c->rax = chosen.count ? 0 : 0x800704c7;                     /* cancelled */
}
FN(g_Result) { ME; NSArray *p = SET(o)[@"chosen"]; W64(c->rdx, p ? VA(item(p[0])) : 0); c->rax = p ? 0 : E_FAIL_; }
FN(g_Results) {
    ME;
    NSArray *p = SET(o)[@"chosen"];
    Obj *l = p ? draw_new(K_ITEMS) : NULL;
    if (l) l->xml = (void *)CFBridgingRetain(p);
    W64(c->rdx, VA(l));
    c->rax = l ? 0 : E_FAIL_;
}
FN(i_Name) { ME; NSString *p = PATHS(o)[0]; uint32_t how = (uint32_t)c->rdx; W64(c->r8, how == 0 || how == 0x80018001 ? give(p.lastPathComponent, 0) : give(p, 1)); OK; }
FN(i_Attributes) { ME; W32(c->r8, 0); OK; }
FN(l_Count) { ME; W32(c->rdx, (uint32_t)PATHS(o).count); OK; }
FN(l_At) { ME; uint32_t i = (uint32_t)c->rdx; int ok = i < PATHS(o).count; W64(c->r8, ok ? VA(item(PATHS(o)[i])) : 0); c->rax = ok ? 0 : E_INVALIDARG_; }

static RTShimFn next_create;
static void *next_ud;
static void w_create(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t id = R32(c->rcx);
    if (id != 0xdc1c5a9c && id != 0xc0b4e2f3) { next_create(c, next_ud); return; }     /* CLSID_FileOpenDialog, ..Save.. */
    Obj *d = draw_new(K_DIALOG);
    d->effect = id == 0xc0b4e2f3;
    d->xml = (void *)CFBridgingRetain([NSMutableDictionary new]);
    W64(A(4), VA(d));
    OK;
}
/* SHCreateItemFromParsingName(name, context, id, out): the folder to start in */
static void w_item(CPU64 *c, void *ud) { (void)ud; W64(c->r9, VA(item(pc_mac_path(c->rcx)))); OK; }
void draw_dialog_register(void) {
    Kind k = K_DIALOG;
    draw_table(k, "IFileDialog", 29);
    draw_set(k, 3, "IFileDialog::Show", g_Show); draw_set(k, 4, "IFileDialog::SetFileTypes", g_Types); draw_set(k, 5, "IFileDialog::SetFileTypeIndex", g_Ok);
    draw_set(k, 6, "IFileDialog::GetFileTypeIndex", g_Index); draw_set(k, 9, "IFileDialog::SetOptions", g_SetOptions); draw_set(k, 10, "IFileDialog::GetOptions", g_GetOptions);
    draw_set(k, 11, "IFileDialog::SetDefaultFolder", g_Folder); draw_set(k, 12, "IFileDialog::SetFolder", g_Folder); draw_set(k, 16, "IFileDialog::GetFileName", g_GetName);
    draw_with(k, 15, "IFileDialog::SetFileName", g_SetText, (uintptr_t)(__bridge void *)@"name"); draw_with(k, 17, "IFileDialog::SetTitle", g_SetText, (uintptr_t)(__bridge void *)@"title");
    draw_with(k, 18, "IFileDialog::SetOkButtonLabel", g_SetText, (uintptr_t)(__bridge void *)@"button"); draw_with(k, 22, "IFileDialog::SetDefaultExtension", g_SetText, (uintptr_t)(__bridge void *)@"extension");
    draw_set(k, 20, "IFileDialog::GetResult", g_Result); draw_set(k, 24, "IFileDialog::SetClientGuid", g_Ok); draw_set(k, 27, "IFileOpenDialog::GetResults", g_Results);
    k = K_ITEM;
    draw_table(k, "IShellItem", 8);
    draw_set(k, 5, "IShellItem::GetDisplayName", i_Name); draw_set(k, 6, "IShellItem::GetAttributes", i_Attributes);
    k = K_ITEMS;
    draw_table(k, "IShellItemArray", 10);
    draw_set(k, 7, "IShellItemArray::GetCount", l_Count); draw_set(k, 8, "IShellItemArray::GetItemAt", l_At);
    next_create = rt_find_shim("CoCreateInstance", &next_ud);
    rt_register_shim("CoCreateInstance", w_create, NULL);
    rt_register_shim("SHCreateItemFromParsingName", w_item, NULL);
}
#endif
