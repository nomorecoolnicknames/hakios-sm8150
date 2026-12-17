/*
 * MiRemoteOnlineCustom.h — Online Flipper-IRDB (9,001+ remotes) browser & Custom Remote Builder
 * for Mi Пульт (MiRemote.app).
 */
#import <UIKit/UIKit.h>

@interface MRCustomStore : NSObject
+ (NSMutableArray<NSDictionary *> *)loadCustomRemotes;
+ (void)saveCustomRemotes:(NSArray<NSDictionary *> *)remotes;
+ (NSDictionary *)findCustomById:(NSString *)rid;
+ (void)upsertCustomRemote:(NSDictionary *)remote;
+ (void)deleteCustomRemoteById:(NSString *)rid;
+ (NSArray<NSDictionary *> *)buttonsFromFlipperIRText:(NSString *)text;
+ (NSString *)exportFlipperIRText:(NSDictionary *)remote;
@end

@interface MRCustomRemoteViewController : UIViewController
/* previewMode = YES shows a prominent "Сохранить" button (for freshly downloaded online remotes). */
- (instancetype)initWithRemote:(NSDictionary *)remote previewMode:(BOOL)preview;
@end

@interface MROnlineCatalogViewController : UIViewController
@end
