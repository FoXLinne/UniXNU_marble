// SPDX-License-Identifier: MIT
// PosterBoard may receive a bundle name as the gallery section title for
// local providers. The localized user-facing name lives in InfoPlist.loctable.
static NSString *(*originalPosterSectionTitle)(id, SEL);

static NSString *posterSectionTitle(id section, SEL selector)
{
    NSString *title = originalPosterSectionTitle(section, selector);
    if (!title.length) return title;
    static NSDictionary *providers;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        providers = [@{
            @"EmojiPosterExtension": @"EmojiPosterExtension",
            @"KaleidoscopePosterApp": @"KaleidoscopePoster",
            @"PridePosterExtension": @"PridePosterExtension",
            @"CollectionsPoster": @"CollectionsPoster",
            @"GradientPosterExtension": @"GradientPosterExtension"
        } copy];
    });
    NSString *provider = providers[title];
    if (!provider) return title;
    NSString *path = [NSString stringWithFormat:
        @"/System/Library/ExtensionKit/Extensions/%@.appex", provider];
    NSBundle *bundle = [NSBundle bundleWithPath:path];
    NSString *name = [bundle objectForInfoDictionaryKey:@"CFBundleDisplayName"];
    return name.length ? name : title;
}

static void installPosterSectionTitles(void)
{
    if (originalPosterSectionTitle) return;
    const char *program = getprogname();
    if (!program || (strcmp(program, "PosterBoard") && strcmp(program, "SpringBoard"))) return;
    Class section = objc_lookUpClass("PRSPosterGallerySection");
    if (!section) return;
    SEL selector = sel_registerName("localizedTitle");
    Method getter = class_getInstanceMethod(section, selector);
    if (!signature(getter, '@', 0, "")) return;
    originalPosterSectionTitle = (NSString *(*)(id, SEL))method_getImplementation(getter);
    class_replaceMethod(section, selector, (IMP)posterSectionTitle, method_getTypeEncoding(getter));
}
