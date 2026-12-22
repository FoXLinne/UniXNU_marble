// SPDX-License-Identifier: GPL-3.0-or-later
#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

NSDictionary *PackageInfo(NSURL *);
NSString *InstallPackage(NSURL *, NSString *);

@interface Installer : UIViewController <UIDocumentPickerDelegate>
@property UILabel *headline, *detail, *metadata;
@property UIButton *pick, *install;
@property UIImageView *icon;
@property UIActivityIndicatorView *spinner;
@property NSURL *staged;
@property NSString *bundleID;
@property BOOL busy;
@end

@implementation Installer
- (UILabel *)label:(UIFontTextStyle)style {
    UILabel *l = [UILabel new];
    l.font = [UIFont preferredFontForTextStyle:style];
    l.adjustsFontForContentSizeCategory = YES;
    l.numberOfLines = 0;
    l.textAlignment = NSTextAlignmentCenter;
    return l;
}
- (UIButton *)button:(NSString *)title action:(SEL)action filled:(BOOL)filled {
    UIButtonConfiguration *c = filled ? UIButtonConfiguration.filledButtonConfiguration :
                                       UIButtonConfiguration.tintedButtonConfiguration;
    c.title = title;
    c.buttonSize = UIButtonConfigurationSizeLarge;
    c.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
    UIButton *b = [UIButton buttonWithConfiguration:c primaryAction:nil];
    [b addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
    return b;
}
- (void)viewDidLoad {
    [super viewDidLoad];
    self.title = @"安装器";
    self.view.backgroundColor = UIColor.systemGroupedBackgroundColor;
    self.view.tintColor = UIColor.systemIndigoColor;
    _icon = [[UIImageView alloc] init];
    _icon.contentMode = UIViewContentModeScaleAspectFit;
    _icon.preferredSymbolConfiguration = [UIImageSymbolConfiguration configurationWithPointSize:66 weight:UIImageSymbolWeightMedium];
    _headline = [self label:UIFontTextStyleTitle2];
    _detail = [self label:UIFontTextStyleBody];
    _metadata = [self label:UIFontTextStyleFootnote];
    _metadata.textColor = _detail.textColor = UIColor.secondaryLabelColor;
    _spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleMedium];
    _spinner.hidesWhenStopped = YES;
    _install = [self button:@"安装到本机" action:@selector(confirm) filled:YES];
    _pick = [self button:@"选择 IPA 文件" action:@selector(choose) filled:NO];
    UIScrollView *scroll = [UIScrollView new];
    scroll.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:scroll];
    UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:@[_icon,_headline,_detail,_metadata,_spinner,_install,_pick]];
    stack.axis = UILayoutConstraintAxisVertical;
    stack.spacing = 13;
    [stack setCustomSpacing:26 afterView:_icon];
    [stack setCustomSpacing:28 afterView:_metadata];
    stack.translatesAutoresizingMaskIntoConstraints = NO;
    [scroll addSubview:stack];
    UILayoutGuide *safe = self.view.safeAreaLayoutGuide, *content = scroll.contentLayoutGuide;
    NSLayoutConstraint *center = [stack.centerYAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.centerYAnchor constant:-20];
    center.priority = 750;
    [NSLayoutConstraint activateConstraints:@[
        [scroll.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor],
        [scroll.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor],
        [scroll.topAnchor constraintEqualToAnchor:safe.topAnchor],
        [scroll.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor],
        [stack.widthAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.widthAnchor constant:-56],
        [stack.leadingAnchor constraintEqualToAnchor:content.leadingAnchor constant:28],
        [stack.trailingAnchor constraintEqualToAnchor:content.trailingAnchor constant:-28],
        [stack.topAnchor constraintGreaterThanOrEqualToAnchor:content.topAnchor constant:24],
        [stack.bottomAnchor constraintEqualToAnchor:content.bottomAnchor constant:-28],center,
        [_icon.heightAnchor constraintEqualToConstant:90]]];
    [self show:@"安装应用" detail:@"从“文件”中选择 .ipa 安装包，核对应用信息后安装。" symbol:@"shippingbox.fill"];
}
- (void)show:(NSString *)title detail:(NSString *)detail symbol:(NSString *)symbol {
    self.headline.text = title;
    self.detail.text = detail;
    self.icon.image = [UIImage systemImageNamed:symbol];
    self.install.hidden = !self.staged || self.busy;
    self.pick.enabled = !self.busy;
    if (self.busy) [self.spinner startAnimating]; else [self.spinner stopAnimating];
    UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification, title);
}
- (void)choose {
    UTType *type = [UTType typeWithFilenameExtension:@"ipa"] ?: UTTypeData;
    UIDocumentPickerViewController *picker = [[UIDocumentPickerViewController alloc]
        initForOpeningContentTypes:@[type] asCopy:NO];
    picker.delegate = self;
    [self presentViewController:picker animated:YES completion:nil];
}
- (void)documentPicker:(UIDocumentPickerViewController *)controller didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls {
    if (urls.firstObject) [self receive:urls.firstObject];
}
- (void)discard {
    if (self.staged) [NSFileManager.defaultManager removeItemAtURL:self.staged.URLByDeletingLastPathComponent error:nil];
    self.staged = nil;
    self.bundleID = nil;
}
- (void)receive:(NSURL *)url {
    [self loadViewIfNeeded];
    if (self.busy || !url.isFileURL) return;
    [self discard];
    self.metadata.text = nil;
    if (![url.pathExtension.lowercaseString isEqual:@"ipa"]) {
        [self show:@"文件类型有误" detail:@"请选择扩展名为 .ipa 的文件。" symbol:@"doc.badge.ellipsis"];
        return;
    }
    self.busy = YES;
    [self show:@"正在读取安装包" detail:url.lastPathComponent symbol:@"doc.zipper"];
    BOOL scoped = [url startAccessingSecurityScopedResource];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0), ^{
        NSFileManager *fm = NSFileManager.defaultManager;
        NSURL *dir = [fm.temporaryDirectory URLByAppendingPathComponent:NSUUID.UUID.UUIDString isDirectory:YES];
        NSURL *copy = [dir URLByAppendingPathComponent:@"install.ipa"];
        __block NSError *error = nil;
        if ([fm createDirectoryAtURL:dir withIntermediateDirectories:NO attributes:@{NSFilePosixPermissions:@0755} error:&error]) {
            NSError *coordError = nil;
            [[[NSFileCoordinator alloc] initWithFilePresenter:nil] coordinateReadingItemAtURL:url
                options:0 error:&coordError byAccessor:^(NSURL *source) {
                    [fm copyItemAtURL:source toURL:copy error:&error];
                }];
            if (coordError) error = coordError;
        }
        if (scoped) [url stopAccessingSecurityScopedResource];
        NSDictionary *info = error ? nil : PackageInfo(copy);
        NSString *size = [NSByteCountFormatter stringFromByteCount:
            [fm attributesOfItemAtPath:copy.path error:nil].fileSize countStyle:NSByteCountFormatterCountStyleFile];
        if (!info) [fm removeItemAtURL:dir error:nil];
        dispatch_async(dispatch_get_main_queue(), ^{
            self.busy = NO;
            if (!info) {
                [self show:@"读取失败" detail:error.localizedDescription ?: @"请检查安装包是否完整，包内应包含一个应用。" symbol:@"exclamationmark.triangle"];
                return;
            }
            self.staged = copy;
            self.bundleID = info[@"CFBundleIdentifier"];
            self.metadata.text = self.bundleID;
            NSString *version = info[@"CFBundleShortVersionString"] ?: info[@"CFBundleVersion"];
            [self show:info[@"CFBundleDisplayName"] ?: info[@"CFBundleName"] ?: url.lastPathComponent
                detail:version ? [NSString stringWithFormat:@"版本 %@ · %@",version,size] : size symbol:@"app.badge"];
        });
    });
}
- (void)confirm {
    if (!self.staged || self.busy) return;
    NSString *title = [NSString stringWithFormat:@"安装“%@”？",self.headline.text];
    UIAlertController *alert = [UIAlertController alertControllerWithTitle:title
        message:[NSString stringWithFormat:@"%@\n同一标识的现有应用会被更新。请确认安装包来源可信。",self.bundleID]
        preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction actionWithTitle:@"取消" style:UIAlertActionStyleCancel handler:nil]];
    NSURL *package = self.staged;
    [alert addAction:[UIAlertAction actionWithTitle:@"安装" style:UIAlertActionStyleDefault handler:^(UIAlertAction *action) {
        if ([package isEqual:self.staged]) [self runInstall];
    }]];
    [self presentViewController:alert animated:YES completion:nil];
}
- (void)runInstall {
    self.busy = YES;
    NSString *name = self.headline.text;
    [self show:@"正在安装" detail:name symbol:@"arrow.down.app"];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0), ^{
        NSString *failure = InstallPackage(self.staged,self.bundleID);
        dispatch_async(dispatch_get_main_queue(), ^{
            self.busy = NO;
            [self discard];
            [self show:failure ? @"安装失败" : @"安装完成" detail:failure ?: name
                symbol:failure ? @"exclamationmark.triangle" : @"checkmark.circle.fill"];
        });
    });
}
@end

@interface App : UIResponder <UIApplicationDelegate, UIWindowSceneDelegate>
@property(nonatomic,strong) UIWindow *window;
@property Installer *installer;
@end
@implementation App
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)opts {
    self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
    self.installer = [Installer new];
    self.window.rootViewController = [[UINavigationController alloc] initWithRootViewController:self.installer];
    [self.window makeKeyAndVisible];
    [self scene:scene openURLContexts:opts.URLContexts];
}
- (void)scene:(UIScene *)scene openURLContexts:(NSSet<UIOpenURLContext *> *)contexts {
    if (contexts.anyObject) [self.installer receive:contexts.anyObject.URL];
}
@end
int main(int argc,char **argv) {
    @autoreleasepool { return UIApplicationMain(argc,argv,nil,NSStringFromClass(App.class)); }
}
