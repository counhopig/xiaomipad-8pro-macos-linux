// SPDX-License-Identifier: BSD-2-Clause-Patent
// No network. Exercise the actual delegate on a fake task and session.
#import "UpdateChecker.m"
#include <assert.h>

@interface TestTask : NSObject
@property (nonatomic) BOOL cancelled, resumed;
@property (nonatomic, strong) NSURLRequest *originalRequest;
@property (nonatomic, strong) NSHTTPURLResponse *response;
@end

@implementation TestTask
- (void)cancel { self.cancelled = YES; }
- (void)resume { self.resumed = YES; }
@end

@interface TestSession : NSObject
@property (nonatomic, strong) TestTask *task;
@property (nonatomic) BOOL finished;
@end

@implementation TestSession
- (TestTask *)dataTaskWithRequest:(NSURLRequest *)request {
    _task = [TestTask new];
    _task.originalRequest = request;
    return _task;
}
- (void)finishTasksAndInvalidate { _finished = YES; }
@end

@interface TestReceiver : PianoUpdateController
@property (nonatomic, strong) NSData *zh, *en;
@end

@implementation TestReceiver
- (void)receivedChinese:(NSData *)zh english:(NSData *)en generation:(NSUInteger)generation {
    assert(generation == 7);
    self.zh = zh;
    self.en = en;
}
@end

static void sendResponse(ChangelogDownload *proxy, TestSession *session, NSInteger status,
                         NSDictionary *headers, BOOL accepted) {
    TestTask *task = session.task;
    task.response = [[NSHTTPURLResponse alloc] initWithURL:task.originalRequest.URL statusCode:status
                                             HTTPVersion:@"HTTP/1.1" headerFields:headers];
    [proxy URLSession:(id)session dataTask:(id)task didReceiveResponse:task.response
        completionHandler:^(NSURLSessionResponseDisposition result) {
            assert((result == NSURLSessionResponseAllow) == accepted);
        }];
}

static void delegateTests(void) {
    NSURLRequest *zh = notesRequest(kChineseURL), *en = notesRequest(kEnglishURL);
    assert([zh.allHTTPHeaderFields isEqual:en.allHTTPHeaderFields]);
    assert(!zh.URL.query && !en.URL.query && !zh.HTTPShouldHandleCookies && !en.HTTPShouldHandleCookies);
    assert([[zh valueForHTTPHeaderField:@"Accept"] isEqual:@"text/plain"]);
    assert([[zh valueForHTTPHeaderField:@"User-Agent"] isEqual:@PIANO_PROJECT_NAME]);
    assert([[zh valueForHTTPHeaderField:@"Accept-Language"] isEqual:@"en-US,en;q=0.9"]);
    TestReceiver *owner = [[TestReceiver alloc] initWithCurrentVersion:@"1.3.2"];
    ChangelogDownload *proxy = [ChangelogDownload new];
    proxy.owner = owner;
    proxy.generation = 7;
    TestSession *session = [TestSession new];
    [session dataTaskWithRequest:zh];
    sendResponse(proxy, session, 200, @{}, YES);
    [proxy URLSession:(id)session dataTask:(id)session.task didReceiveData:[NSMutableData dataWithLength:ChangelogByteLimit]];
    assert(!session.task.cancelled);
    [proxy URLSession:(id)session dataTask:(id)session.task didReceiveData:[NSData dataWithBytes:"X" length:1]];
    assert(session.task.cancelled);
    [proxy URLSession:(id)session task:(id)session.task didCompleteWithError:nil];
    assert(session.task.resumed && [session.task.originalRequest.URL isEqual:en.URL]);
    sendResponse(proxy, session, 200, @{}, YES);
    NSData *bytes = [@"## 1.4.0\nrelease" dataUsingEncoding:NSUTF8StringEncoding];
    [proxy URLSession:(id)session dataTask:(id)session.task didReceiveData:bytes];
    [proxy URLSession:(id)session task:(id)session.task didCompleteWithError:nil];
    assert(session.finished && !owner.zh && [owner.en isEqual:bytes]);
    ChangelogSnapshot *snapshot = parsePair(owner.zh, owner.en, YES, @"1.4.0");
    assert(snapshot.partial && !snapshot.chinese && snapshot.comparison == UpToDate);
    sendResponse([ChangelogDownload new], session, 200, @{@"Content-Length":@"1048577"}, NO);
    sendResponse([ChangelogDownload new], session, 404, @{}, NO);
    sendResponse([ChangelogDownload new], session, 200, @{@"Content-Type":@"text/html"}, NO);
    __block BOOL denied = NO;
    [proxy URLSession:(id)session task:(id)session.task willPerformHTTPRedirection:session.task.response
            newRequest:en completionHandler:^(NSURLRequest *r) { denied = !r; }];
    assert(denied && session.task.cancelled);
}

static void selectionTests(void) {
    NSData *zh = [@"##\t2.0.0\nnew\n## 1.4.0\ninstalled" dataUsingEncoding:NSUTF8StringEncoding];
    NSData *en = [@"  ## 2.0.0\nnew\n## 1.3.0\nold\n## 1.2.0\nolder" dataUsingEncoding:NSUTF8StringEncoding];
    for (int language = 0; language < 2; ++language) {
        ChangelogSnapshot *snapshot = parsePair(zh, en, language, @"1.4.0");
        assert(snapshot.chinese && snapshot.partial && snapshot.comparison == NewerAvailable);
        assert([snapshot.latest isEqual:@"2.0.0"] && [snapshot.current isEqual:@"1.4.0"]);
        snapshot = parsePair(en, zh, language, @"1.4.0");
        assert(!snapshot.chinese && snapshot.partial && snapshot.comparison == NewerAvailable);
    }
    NSData *invalid = [@"## 2.0.0\n<!-- release notes pending -->\n## 1.4.0\ninstalled" dataUsingEncoding:NSUTF8StringEncoding];
    assert(!parsePair(invalid, invalid, YES, @"1.4.0"));
    ChangelogSnapshot *fallback = parsePair(invalid, zh, YES, @"1.4.0");
    PianoUpdateController *updates = [[PianoUpdateController alloc] initWithCurrentVersion:@"1.4.0"];
    [updates setValue:fallback forKey:@"snapshot"];
    __block unsigned calls = 0;
    updates.onRestartToUpdate = ^{ ++calls; };
    [updates setState:PianoUpdateStateAvailable];
    [updates restartToUpdate:nil];
    assert(!calls);
    updates.updateBootAvailable = YES;
    [updates restartToUpdate:nil];
    assert(calls == 1);
    for (NSNumber *state in @[@(PianoUpdateStateChecking), @(PianoUpdateStateFailed), @(PianoUpdateStateUpToDate)]) {
        [updates setState:state.integerValue];
        [updates restartToUpdate:nil];
        assert(calls == 1);
    }
    assert(!fallback.chinese && fallback.partial && fallback.comparison == NewerAvailable);
}

static void notesTests(void) {
    assert(!safeLink(@"javascript:alert(1)") && !safeLink(@"file:///tmp/test"));
    assert(!safeLink(@"http://example.org") && !safeLink(@"https://user:pw@example.org"));
    assert(!safeLink(@"//example.org") && !safeLink(@"../wrong"));
    NSURL *relative = safeLink(@"docs/INSTALL.en.md#upgrade");
    assert([relative.absoluteString isEqual:[kProjectBase stringByAppendingString:@"docs/INSTALL.en.md#upgrade"]]);
    assert([safeLink(@"#charge").fragment isEqual:@"charge"]);
    NSUInteger budget = 1024;
    NSString *markdown = @"## Test\n\n1. first\n   - **`command`**\n\n> quote\n\n"
        @"```c\nint sample;\n```\n\n[guide](docs/INSTALL.en.md#upgrade) [bad](file:///tmp/bad)";
    NSAttributedString *styled = renderSection(markdown, &budget);
    assert([styled.string containsString:@"1. "] && [styled.string containsString:@"quote"]);
    NSRange code = [styled.string rangeOfString:@"command"];
    assert(code.location != NSNotFound);
    NSFont *font = [styled attribute:NSFontAttributeName atIndex:code.location effectiveRange:NULL];
    assert(font.fontDescriptor.symbolicTraits & NSFontDescriptorTraitMonoSpace);
    NSRange guide = [styled.string rangeOfString:@"guide"];
    assert(guide.location != NSNotFound);
    assert([[styled attribute:NSLinkAttributeName atIndex:guide.location effectiveRange:NULL] isEqual:relative]);
    NSRange bad = [styled.string rangeOfString:@"bad"];
    assert(bad.location != NSNotFound && ![styled attribute:NSLinkAttributeName atIndex:bad.location effectiveRange:NULL]);
    budget = 0;
    assert([renderSection(markdown, &budget).string hasPrefix:markdown]);
}

int main(void) {
    @autoreleasepool {
        delegateTests();
        selectionTests();
        [NSApplication sharedApplication];
        notesTests();
    }
    return 0;
}
