// SPDX-License-Identifier: BSD-2-Clause-Patent
// Fetch both project changelogs with identical requests for every locale.
// Only user actions may open a link. Rendering never loads remote resources.
#import "UpdateChecker.h"
#import "ChangelogParser.h"

#ifndef PIANO_PROJECT_NAME
#define PIANO_PROJECT_NAME "xiaomipad-8pro-macos-linux"
#endif
#ifndef PIANO_PROJECT_REPO
#define PIANO_PROJECT_REPO "counhopig/xiaomipad-8pro-macos-linux"
#endif
#ifndef PIANO_BRANCH
#define PIANO_BRANCH "main"
#endif

static NSString *const kChineseURL =
    @"https://raw.githubusercontent.com/" @PIANO_PROJECT_REPO @"/" @PIANO_BRANCH @"/CHANGELOG.md";
static NSString *const kEnglishURL =
    @"https://raw.githubusercontent.com/" @PIANO_PROJECT_REPO @"/" @PIANO_BRANCH @"/CHANGELOG.en.md";
static NSString *const kProjectBase =
    @"https://github.com/" @PIANO_PROJECT_REPO @"/blob/" @PIANO_BRANCH @"/";
static NSString *const kReleasesWebURL =
    @"https://github.com/" @PIANO_PROJECT_REPO @"/releases";
// Per file, allow one stalled request interval and one more for transfer.
static const NSTimeInterval kRequestTimeout = 15;
static const NSTimeInterval kResourceTimeout = 30;
static NSString *const kLastCheckDefaultsKey = @"LastChangelogAttemptTimestamp";

static NSString *L(NSString *key) {
    return NSLocalizedString(key, nil);
}

static BOOL isChineseLocalization(void) {
    return [NSBundle.mainBundle.preferredLocalizations.firstObject hasPrefix:@"zh"];
}

static NSURL *safeLink(id raw) {
    NSString *text = [raw isKindOfClass:NSURL.class] ? [raw relativeString] :
                     [raw isKindOfClass:NSString.class] ? raw : nil;
    if (!text.length || [text hasPrefix:@"//"] || [text containsString:@"\\"] ||
        [text rangeOfCharacterFromSet:NSCharacterSet.controlCharacterSet].location != NSNotFound)
        return nil;
    NSURL *url = [NSURL URLWithString:text];
    if (!url) return nil;
    if ([text hasPrefix:@"#"]) return url;
    if (!url.scheme) {
        url = [NSURL URLWithString:text relativeToURL:[NSURL URLWithString:kProjectBase]].absoluteURL;
        if (![url.standardizedURL.absoluteString hasPrefix:kProjectBase]) return nil;
    }
    if (![url.scheme.lowercaseString isEqual:@"https"] || !url.host.length || url.user || url.password) return nil;
    return url;
}

static NSString *headingAnchor(NSString *heading) {
    NSMutableString *slug = [NSMutableString string];
    NSCharacterSet *letters = NSCharacterSet.alphanumericCharacterSet;
    NSString *lower = heading.lowercaseString;
    for (NSUInteger i = 0; i < lower.length; ++i) {
        unichar c = [lower characterAtIndex:i];
        if ([letters characterIsMember:c] || c == '-' || c == '_') [slug appendFormat:@"%C", c];
        else if (c == ' ') [slug appendString:@"-"];
    }
    return slug;
}

static NSFont *runFont(NSInteger heading, BOOL code, NSInlinePresentationIntent traits) {
    CGFloat size = heading == 1 ? 21 : heading == 2 ? 18 : heading == 3 ? 15 : 13;
    BOOL strong = heading || (traits & NSInlinePresentationIntentStronglyEmphasized);
    NSFontWeight weight = strong ? NSFontWeightBold : NSFontWeightRegular;
    NSFont *font = code ? [NSFont monospacedSystemFontOfSize:size - 1 weight:weight] :
                          [NSFont systemFontOfSize:size weight:weight];
    if (traits & NSInlinePresentationIntentEmphasized) {
        NSFontDescriptor *base = font.fontDescriptor;
        NSFontDescriptor *italic = [base fontDescriptorWithSymbolicTraits:base.symbolicTraits | NSFontDescriptorTraitItalic];
        if (italic) font = [NSFont fontWithDescriptor:italic size:font.pointSize] ?: font;
    }
    return font;
}

static NSAttributedString *plainSection(NSString *text) {
    return [[NSAttributedString alloc] initWithString:[text stringByAppendingString:@"\n\n"]
        attributes:@{NSFontAttributeName: [NSFont systemFontOfSize:13], NSForegroundColorAttributeName: NSColor.labelColor}];
}

// Foundation parses complete blocks and inline intent. Copy only whitelisted
// attributes into a fresh string, dropping attachments, image URLs and HTML.
static NSAttributedString *renderSection(NSString *text, NSUInteger *budget) {
    if (!text.length || !*budget || text.length > ChangelogByteLimit / 4) return plainSection(text);
    NSAttributedStringMarkdownParsingOptions *opts = [NSAttributedStringMarkdownParsingOptions new];
    opts.interpretedSyntax = NSAttributedStringMarkdownInterpretedSyntaxFull;
    opts.failurePolicy = NSAttributedStringMarkdownParsingFailureReturnError;
    opts.allowsExtendedAttributes = NO;
    NSAttributedString *parsed = [[NSAttributedString alloc] initWithMarkdownString:text options:opts baseURL:nil error:nil];
    if (!parsed) return plainSection(text);
    NSMutableAttributedString *result = [NSMutableAttributedString new];
    __block NSInteger previousBlock = -1, previousItem = -1;
    __block NSUInteger runs = 0;
    __block BOOL fallback = NO;
    [parsed enumerateAttributesInRange:NSMakeRange(0, parsed.length) options:0
        usingBlock:^(NSDictionary<NSAttributedStringKey, id> *attributes, NSRange range, BOOL *stop) {
        if (++runs > 8192 || !*budget) {
            fallback = *stop = YES;
            return;
        }
        --*budget;
        NSInlinePresentationIntent traits = [attributes[NSInlinePresentationIntentAttributeName] unsignedIntegerValue];
        if (attributes[NSAttachmentAttributeName] || attributes[NSImageURLAttributeName] ||
            (traits & (NSInlinePresentationIntentInlineHTML | NSInlinePresentationIntentBlockHTML))) return;
        NSPresentationIntent *block = attributes[NSPresentationIntentAttributeName];
        NSInteger heading = 0, quoteDepth = 0, depth = 0, item = -1, ordinal = 0;
        BOOL fenced = NO, ordered = NO;
        for (NSPresentationIntent *node = block; node; node = node.parentIntent) {
            if (node.intentKind == NSPresentationIntentKindHeader) heading = node.headerLevel;
            if (node.intentKind == NSPresentationIntentKindBlockQuote) ++quoteDepth;
            if (node.intentKind == NSPresentationIntentKindCodeBlock) fenced = YES;
            if (node.intentKind == NSPresentationIntentKindListItem) {
                if (item == -1) {
                    item = node.identity;
                    ordered = node.parentIntent.intentKind == NSPresentationIntentKindOrderedList;
                    ordinal = node.ordinal;
                }
                ++depth;
            }
            if (depth + quoteDepth > 16) {
                fallback = *stop = YES;
                return;
            }
        }
        BOOL code = fenced || (traits & NSInlinePresentationIntentCode);
        BOOL newBlock = block && previousBlock != block.identity;
        NSMutableParagraphStyle *style = [NSMutableParagraphStyle new];
        style.paragraphSpacingBefore = heading ? 10 : 0;
        style.paragraphSpacing = depth ? 4 : 7;
        style.lineSpacing = 2;
        style.headIndent = 16 * quoteDepth + 24 * depth + (fenced ? 12 : 0);
        style.firstLineHeadIndent = style.headIndent;
        NSString *prefix = @"";
        if (newBlock) {
            if (result.length && ![result.string hasSuffix:@"\n"])
                [result appendAttributedString:[[NSAttributedString alloc] initWithString:@"\n"]];
            previousBlock = block.identity;
            if (quoteDepth) prefix = @"▏ ";
            if (depth && item != previousItem) {
                style.firstLineHeadIndent -= 24;
                prefix = [prefix stringByAppendingString:ordered ?
                    [NSString stringWithFormat:@"%ld. ", (long)ordinal] : depth > 1 ? @"◦  " : @"•  "];
            }
            previousItem = item;
        }
        NSMutableDictionary *a = [@{ NSFontAttributeName: runFont(heading, code, traits),
            NSParagraphStyleAttributeName: style,
            NSForegroundColorAttributeName: quoteDepth ? NSColor.secondaryLabelColor : NSColor.labelColor } mutableCopy];
        if (prefix.length) [result appendAttributedString:[[NSAttributedString alloc] initWithString:prefix attributes:a]];
        if (code) a[NSBackgroundColorAttributeName] = NSColor.quaternaryLabelColor;
        if (traits & NSInlinePresentationIntentStrikethrough) a[NSStrikethroughStyleAttributeName] = @1;
        NSURL *link = safeLink(attributes[NSLinkAttributeName]);
        if (link && !fenced) a[NSLinkAttributeName] = link;
        if (heading) a[@"ChangelogHeader"] = @(block.identity);
        NSString *piece = [parsed.string substringWithRange:range];
        [result appendAttributedString:[[NSAttributedString alloc] initWithString:piece attributes:a]];
    }];
    if (fallback) return plainSection(text);
    [result appendAttributedString:[[NSAttributedString alloc] initWithString:@"\n\n"]];
    return [result copy];
}

static NSString *sectionString(const ChangelogDocument *doc, size_t from, size_t end) {
    return [[NSString alloc] initWithBytes:doc->text + from length:end - from encoding:NSUTF8StringEncoding];
}

static NSString *versionString(const ChangelogSection *section) {
    const uint32_t *v = section->version;
    return [NSString stringWithFormat:@"%u.%u.%u", v[0], v[1], v[2]];
}

@interface ChangelogSnapshot : NSObject
@property (nonatomic, readonly) ChangelogComparison comparison;
@property (nonatomic, readonly) BOOL partial, chinese;
@property (nonatomic, readonly, copy) NSDate *checked;
@property (nonatomic, readonly, copy) NSString *latest, *current;
@property (nonatomic, readonly, copy) NSArray<NSString *> *sections;
@property (nonatomic, readonly, copy) NSArray<NSString *> *headings;
@property (nonatomic, readonly) NSUInteger initialCount;
- (instancetype)initWithDocument:(const ChangelogDocument *)doc chinese:(BOOL)chinese
                         partial:(BOOL)partial local:(NSString *)local;
@end

@implementation ChangelogSnapshot
- (instancetype)initWithDocument:(const ChangelogDocument *)doc chinese:(BOOL)chinese
                         partial:(BOOL)partial local:(NSString *)local {
    self = [super init];
    if (!self) return nil;
    _comparison = doc->comparison;
    _chinese = chinese;
    _partial = partial;
    _checked = [NSDate date];
    if (doc->latest != SIZE_MAX) _latest = versionString(&doc->sections[doc->latest]);
    if (doc->current != SIZE_MAX) _current = versionString(&doc->sections[doc->current]);
    NSMutableArray<NSNumber *> *release = [NSMutableArray array], *history = [NSMutableArray array];
    uint32_t installed[3];
    BOOL valid = piano_installed_version(local.UTF8String, installed, NULL);
    for (size_t i = 0; i < doc->count; ++i) {
        const ChangelogSection *part = &doc->sections[i];
        if (part->eligible && (i == doc->latest || (valid && version_compare(part->version, installed) >= 0)))
            [release addObject:@(i)];
        else [history addObject:@(i)];
    }
    [release sortUsingComparator:^NSComparisonResult(NSNumber *a, NSNumber *b) {
        return (NSComparisonResult)version_compare(doc->sections[b.unsignedIntegerValue].version,
                                                   doc->sections[a.unsignedIntegerValue].version);
    }];
    NSMutableArray *sections = [NSMutableArray array], *headings = [NSMutableArray array];
    if (doc->preamble) {
        [sections addObject:sectionString(doc, 0, doc->preamble)];
        [headings addObject:@""];
    }
    _initialCount = sections.count + (release.count ?: history.count);
    for (NSNumber *index in [release arrayByAddingObjectsFromArray:history]) {
        const ChangelogSection *part = &doc->sections[index.unsignedIntegerValue];
        [sections addObject:sectionString(doc, part->heading.start, part->body.end)];
        [headings addObject:part->eligible ? versionString(part) : sectionString(doc, part->title.start, part->title.end)];
    }
    _headings = [headings copy];
    _sections = [sections copy];
    return self;
}
@end

static ChangelogSnapshot *parsePair(NSData *zh, NSData *en, BOOL chinese, NSString *local) {
    ChangelogDocument *docs = calloc(2, sizeof(*docs));
    if (!docs) return nil;
    const ChangelogDocument *a = changelog_parse(zh.bytes, zh.length, local.UTF8String, &docs[0]) == ChangelogOK ? &docs[0] : NULL;
    const ChangelogDocument *b = changelog_parse(en.bytes, en.length, local.UTF8String, &docs[1]) == ChangelogOK ? &docs[1] : NULL;
    bool partial;
    const ChangelogDocument *chosen = changelog_select(chinese ? a : b, chinese ? b : a, &partial);
    ChangelogSnapshot *result = chosen ? [[ChangelogSnapshot alloc] initWithDocument:chosen chinese:chosen == a
        partial:partial local:local] : nil;
    free(docs[0].text);
    free(docs[1].text);
    free(docs);
    return result;
}

@interface PianoUpdateController () <NSTextViewDelegate>
- (void)receivedChinese:(NSData *)zh english:(NSData *)en generation:(NSUInteger)generation;
@end

// NSURLSession retains its delegate until invalidation. The proxy has a weak
// owner and keeps only one bounded mutable response on its serial delegate queue.
@interface ChangelogDownload : NSObject <NSURLSessionDataDelegate>
@property (nonatomic, weak) PianoUpdateController *owner;
@property (nonatomic) NSUInteger generation;
@end

static NSMutableURLRequest *notesRequest(NSString *endpoint) {
    NSMutableURLRequest *request = [NSMutableURLRequest requestWithURL:[NSURL URLWithString:endpoint]
        cachePolicy:NSURLRequestReloadIgnoringLocalCacheData timeoutInterval:kRequestTimeout];
    request.HTTPShouldHandleCookies = NO;
    [request setValue:@"text/plain" forHTTPHeaderField:@"Accept"];
    [request setValue:@PIANO_PROJECT_NAME forHTTPHeaderField:@"User-Agent"];
    [request setValue:@"en-US,en;q=0.9" forHTTPHeaderField:@"Accept-Language"];
    return request;
}

@implementation ChangelogDownload {
    NSMutableData *_buffer;
    NSData *_chinese;
    BOOL _second, _rejected;
}

- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task
    willPerformHTTPRedirection:(NSHTTPURLResponse *)response newRequest:(NSURLRequest *)request
    completionHandler:(void (^)(NSURLRequest *))completion {
    (void)session; (void)response; (void)request;
    _rejected = YES;
    completion(nil);
    [task cancel];
}

- (void)URLSession:(NSURLSession *)session dataTask:(NSURLSessionDataTask *)task
    didReceiveResponse:(NSURLResponse *)response completionHandler:(void (^)(NSURLSessionResponseDisposition))completion {
    (void)session;
    BOOL ok = !_rejected && [response isKindOfClass:NSHTTPURLResponse.class] &&
        ((NSHTTPURLResponse *)response).statusCode == 200 &&
        [response.URL isEqual:task.originalRequest.URL] && response.expectedContentLength <= ChangelogByteLimit &&
        ![response.MIMEType.lowercaseString isEqual:@"text/html"];
    if (ok) _buffer = [NSMutableData data];
    else _rejected = YES;
    completion(ok ? NSURLSessionResponseAllow : NSURLSessionResponseCancel);
}

- (void)URLSession:(NSURLSession *)session dataTask:(NSURLSessionDataTask *)task didReceiveData:(NSData *)data {
    (void)session;
    if (_rejected || !_buffer || !changelog_fits(_buffer.length, data.length)) {
        _rejected = YES;
        _buffer = nil;
        [task cancel];
        return;
    }
    [_buffer appendData:data];
}

- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task didCompleteWithError:(NSError *)error {
    if (!self.owner) return;
    // The expected length can be the compressed size. URLSession reports a
    // premature EOF as an error. Check unencoded content lengths as well.
    NSHTTPURLResponse *reply = (NSHTTPURLResponse *)task.response;
    BOOL truncated = [reply isKindOfClass:NSHTTPURLResponse.class] && reply.expectedContentLength >= 0 &&
        ![reply valueForHTTPHeaderField:@"Content-Encoding"] && (int64_t)_buffer.length != reply.expectedContentLength;
    NSData *result = !error && !_rejected && !truncated && _buffer.length ? _buffer : nil;
    _buffer = nil;
    _rejected = NO;
    if (!_second) {
        _chinese = result;
        _second = YES;
        [[session dataTaskWithRequest:notesRequest(kEnglishURL)] resume];
    } else {
        [session finishTasksAndInvalidate];
        [self.owner receivedChinese:_chinese english:result generation:self.generation];
    }
}
@end

@implementation PianoUpdateController {
    NSString *_currentVersion;
    NSURLSession *_session;
    NSOperationQueue *_worker;
    NSUInteger _generation, _renderGeneration;
    ChangelogSnapshot *_snapshot;
    NSPanel *_panel;
    NSTextView *_textView;
    NSTextField *_status;
    NSButton *_restart, *_retry, *_history, *_installed, *_newest;
    NSDictionary<NSString *, NSNumber *> *_offsets;
    NSArray<NSString *> *_visibleSections;
    NSArray<NSAttributedString *> *_rendered;
    BOOL _expanded, _noEligible;
    NSString *_pendingAnchor;
}

- (instancetype)initWithCurrentVersion:(NSString *)currentVersion {
    self = [super init];
    if (!self) return nil;
    _currentVersion = [currentVersion copy] ?: @"";
    _worker = [NSOperationQueue new];
    _worker.maxConcurrentOperationCount = 1;
    _worker.qualityOfService = NSQualityOfServiceUtility;
    return self;
}

- (void)dealloc {
    [_session invalidateAndCancel];
    [_worker cancelAllOperations];
}

- (NSString *)latestAvailableVersion {
    return _state == PianoUpdateStateAvailable ? _snapshot.latest : nil;
}

- (void)setState:(PianoUpdateState)state {
    _state = state;
    if (self.onStateChange) self.onStateChange();
    if (_panel.visible) [self refreshPanelText];
}

- (void)checkIfDue {
    double last = [NSUserDefaults.standardUserDefaults doubleForKey:kLastCheckDefaultsKey];
    if (changelog_due(last, NSDate.date.timeIntervalSince1970)) [self checkNow];
}

- (void)checkNow {
    if (_state == PianoUpdateStateChecking) return;
    [NSUserDefaults.standardUserDefaults setDouble:NSDate.date.timeIntervalSince1970 forKey:kLastCheckDefaultsKey];
    [self setState:PianoUpdateStateChecking];
    NSURLSessionConfiguration *cfg = NSURLSessionConfiguration.ephemeralSessionConfiguration;
    cfg.URLCache = nil;
    cfg.HTTPCookieStorage = nil;
    cfg.HTTPCookieAcceptPolicy = NSHTTPCookieAcceptPolicyNever;
    cfg.HTTPShouldSetCookies = NO;
    cfg.URLCredentialStorage = nil;
    cfg.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
    cfg.timeoutIntervalForRequest = kRequestTimeout;
    cfg.timeoutIntervalForResource = kResourceTimeout;
    ChangelogDownload *proxy = [ChangelogDownload new];
    proxy.owner = self;
    proxy.generation = ++_generation;
    NSOperationQueue *queue = [NSOperationQueue new];
    queue.maxConcurrentOperationCount = 1;
    _session = [NSURLSession sessionWithConfiguration:cfg delegate:proxy delegateQueue:queue];
    [[_session dataTaskWithRequest:notesRequest(kChineseURL)] resume];
}

- (void)receivedChinese:(NSData *)zh english:(NSData *)en generation:(NSUInteger)generation {
    NSString *local = _currentVersion;
    __weak typeof(self) weakSelf = self;
    [_worker addOperationWithBlock:^{
        ChangelogSnapshot *snapshot = parsePair(zh, en, isChineseLocalization(), local);
        dispatch_async(dispatch_get_main_queue(), ^{
            PianoUpdateController *controller = weakSelf;
            if (!controller || generation != controller->_generation) return;
            controller->_session = nil;
            controller->_noEligible = snapshot && snapshot.comparison == NoEligibleReleases;
            // A document containing only inherited history cannot displace a verified snapshot.
            if (!snapshot || (controller->_noEligible && controller->_snapshot)) {
                [controller setState:PianoUpdateStateFailed];
                return;
            }
            controller->_snapshot = snapshot;
            PianoUpdateState state = PianoUpdateStateIdle;
            if (snapshot.comparison == NewerAvailable) state = PianoUpdateStateAvailable;
            if (snapshot.comparison == UpToDate && !snapshot.partial) state = PianoUpdateStateUpToDate;
            if (snapshot.comparison == NoEligibleReleases) state = PianoUpdateStateFailed;
            [controller setState:state];
        });
    }];
}

- (NSString *)resultLabel {
    if (_state == PianoUpdateStateChecking) return L(@"changelog.loading");
    if (_state == PianoUpdateStateFailed && _noEligible) return L(@"changelog.emptyBody");
    if (!_snapshot || _state == PianoUpdateStateFailed)
        return L(@"changelog.fetchFailed");
    switch (_snapshot.comparison) {
        case NewerAvailable: return [NSString stringWithFormat:L(@"changelog.newer"), _snapshot.latest];
        case InstalledAhead: return [NSString stringWithFormat:L(@"changelog.ahead"), _currentVersion];
        case MissingCurrent: return [NSString stringWithFormat:L(@"changelog.notFoundForVersion"), _currentVersion];
        case NoEligibleReleases: return L(@"changelog.emptyBody");
        case InvalidLocalVersion: return L(@"changelog.invalid");
        case UpToDate: return _snapshot.partial ? L(@"changelog.partial") : L(@"update.upToDate");
    }
}

- (void)setUpdateBootAvailable:(BOOL)available {
    _updateBootAvailable = available;
    _restart.enabled = available;
}

- (void)restartToUpdate:(id)sender {
    (void)sender;
    if (self.latestAvailableVersion && self.updateBootAvailable && self.onRestartToUpdate)
        self.onRestartToUpdate();
}

- (void)refreshPanelText {
    _restart.hidden = !self.latestAvailableVersion || !self.onRestartToUpdate;
    _restart.enabled = self.updateBootAvailable;
    NSString *summary = [self resultLabel];
    if (_snapshot) {
        NSString *lang = _snapshot.chinese ? @"中文" : @"English";
        NSString *time = [NSDateFormatter localizedStringFromDate:_snapshot.checked dateStyle:NSDateFormatterShortStyle
                                                       timeStyle:NSDateFormatterShortStyle];
        NSString *stamp = [NSString stringWithFormat:L(@"changelog.stale"), time, lang];
        if (_snapshot.partial && ![summary isEqual:L(@"changelog.partial")])
            stamp = [stamp stringByAppendingFormat:@" · %@", L(@"changelog.partial")];
        summary = [summary stringByAppendingFormat:@"\n%@", stamp];
    }
    _status.stringValue = summary;
    _status.toolTip = summary;
    _retry.enabled = _state != PianoUpdateStateChecking;
    _history.enabled = _snapshot.initialCount < _snapshot.sections.count && !_expanded;
    _installed.enabled = _snapshot.current != nil;
    _newest.enabled = _snapshot.latest != nil;
    if (!_snapshot) return;
    NSUInteger count = _expanded ? _snapshot.sections.count : _snapshot.initialCount;
    NSArray *sections = [_snapshot.sections subarrayWithRange:NSMakeRange(0, count)];
    if ([_visibleSections isEqual:sections]) {
        ++_renderGeneration;
        return;
    }
    NSArray *oldText = _visibleSections;
    NSArray *oldRuns = _rendered;
    NSArray *headings = _snapshot.headings;
    NSUInteger generation = ++_renderGeneration;
    __weak typeof(self) weakSelf = self;
    NSBlockOperation *operation = [NSBlockOperation new];
    __weak NSBlockOperation *weakOperation = operation;
    [operation addExecutionBlock:^{
        NSMutableArray *runs = [NSMutableArray array];
        NSMutableDictionary *offsets = [NSMutableDictionary dictionary];
        NSUInteger length = 0, budget = 32768;
        for (NSUInteger i = 0; i < sections.count; ++i) {
            if (!weakSelf || weakOperation.cancelled) return;
            NSString *text = sections[i];
            NSUInteger old = [oldText indexOfObject:text];
            NSAttributedString *styled = oldRuns && old != NSNotFound ? oldRuns[old] : renderSection(text, &budget);
            [runs addObject:styled];
            offsets[headings[i]] = @(length);
            NSUInteger base = length;
            [styled enumerateAttribute:@"ChangelogHeader" inRange:NSMakeRange(0, styled.length) options:0
                            usingBlock:^(id value, NSRange range, BOOL *stop) {
                (void)stop;
                if (!value) return;
                NSString *anchor = headingAnchor([styled.string substringWithRange:range]);
                if (anchor.length && !offsets[anchor]) offsets[anchor] = @(base + range.location);
            }];
            length += styled.length;
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            PianoUpdateController *controller = weakSelf;
            if (!controller || controller->_renderGeneration != generation) return;
            [controller applySections:sections runs:runs offsets:offsets];
        });
    }];
    [_worker addOperation:operation];
}

- (void)applySections:(NSArray *)sections runs:(NSArray *)runs offsets:(NSDictionary *)offsets {
    NSUInteger common = 0, start = 0;
    while (common < runs.count && common < _rendered.count && runs[common] == _rendered[common]) {
        start += [runs[common] length];
        ++common;
    }
    NSTextStorage *storage = _textView.textStorage;
    [storage beginEditing];
    [storage deleteCharactersInRange:NSMakeRange(start, storage.length - start)];
    for (NSUInteger i = common; i < runs.count; ++i) [storage appendAttributedString:runs[i]];
    [storage endEditing];
    _offsets = [offsets copy];
    _visibleSections = [sections copy];
    _rendered = [runs copy];
    if (_pendingAnchor) [self jumpTo:_pendingAnchor];
}

- (void)jumpTo:(NSString *)heading {
    if (!heading.length) return;
    NSNumber *offset = _offsets[heading];
    if (!offset && !_visibleSections) {
        _pendingAnchor = heading;
        return;
    }
    if (!offset && !_expanded) {
        _pendingAnchor = heading;
        [self showHistory:nil];
        return;
    }
    _pendingAnchor = nil;
    if (offset) [_textView scrollRangeToVisible:NSMakeRange(offset.unsignedIntegerValue, 0)];
}

- (BOOL)textView:(NSTextView *)textView clickedOnLink:(id)link atIndex:(NSUInteger)index {
    (void)textView; (void)index;
    NSURL *url = safeLink(link);
    if ([url.relativeString hasPrefix:@"#"]) [self jumpTo:url.fragment.stringByRemovingPercentEncoding];
    else if (url.fragment.length &&
             ([url.absoluteString hasPrefix:[kProjectBase stringByAppendingString:@"CHANGELOG.md#"]] ||
              [url.absoluteString hasPrefix:[kProjectBase stringByAppendingString:@"CHANGELOG.en.md#"]]))
        [self jumpTo:url.fragment.stringByRemovingPercentEncoding];
    else if (url) [[NSWorkspace sharedWorkspace] openURL:url];
    return YES;
}

- (void)showHistory:(id)sender {
    (void)sender;
    _expanded = YES;
    [self refreshPanelText];
}
- (void)showInstalled:(id)sender { (void)sender; [self jumpTo:_snapshot.current]; }
- (void)showNewest:(id)sender { (void)sender; [self jumpTo:_snapshot.latest]; }
- (void)retry:(id)sender { (void)sender; [self checkNow]; }

- (void)ensurePanel {
    if (_panel) return;
    NSRect frame = NSMakeRect(0, 0, 680, 540);
    _panel = [[NSPanel alloc] initWithContentRect:frame
                                        styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                   NSWindowStyleMaskResizable)
                                          backing:NSBackingStoreBuffered
                                            defer:NO];
    _panel.title = L(@"changelog.title");
    _panel.releasedWhenClosed = NO;

    NSView *root = _panel.contentView;
    const CGFloat footerH = 70.0;
    const CGFloat headerH = 78.0;

    NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, footerH, frame.size.width,
                                                                          frame.size.height - footerH - headerH)];
    scroll.hasVerticalScroller = YES;
    scroll.autohidesScrollers = YES;
    scroll.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    scroll.drawsBackground = YES;
    scroll.backgroundColor = [NSColor textBackgroundColor];

    _textView = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, scroll.contentSize.width,
                                                             scroll.contentSize.height)];
    _textView.delegate = self;
    _textView.editable = NO;
    _textView.automaticLinkDetectionEnabled = NO;
    _textView.importsGraphics = NO;
    _textView.selectable = YES;
    _textView.drawsBackground = YES;
    _textView.backgroundColor = [NSColor textBackgroundColor];
    _textView.textContainerInset = NSMakeSize(16.0, 14.0);
    _textView.minSize = NSMakeSize(0.0, scroll.contentSize.height);
    _textView.maxSize = NSMakeSize(FLT_MAX, FLT_MAX);
    _textView.verticallyResizable = YES;
    _textView.horizontallyResizable = NO;
    _textView.autoresizingMask = NSViewWidthSizable;
    _textView.textContainer.containerSize = NSMakeSize(scroll.contentSize.width - 32.0, FLT_MAX);
    _textView.textContainer.widthTracksTextView = YES;
    scroll.documentView = _textView;
    [root addSubview:scroll];

    NSBox *sep = [[NSBox alloc] initWithFrame:NSMakeRect(0, footerH - 1.0, frame.size.width, 1.0)];
    sep.boxType = NSBoxSeparator;
    sep.autoresizingMask = NSViewWidthSizable | NSViewMaxYMargin;
    [root addSubview:sep];

    NSTextField *hint = [NSTextField labelWithString:L(@"changelog.upgradeHint")];
    hint.font = [NSFont systemFontOfSize:12.0];
    hint.textColor = [NSColor secondaryLabelColor];
    hint.frame = NSMakeRect(16, 40, frame.size.width - 32, 18);
    hint.autoresizingMask = NSViewWidthSizable | NSViewMaxYMargin;
    [root addSubview:hint];

    _status = [NSTextField wrappingLabelWithString:@""];
    _status.font = [NSFont systemFontOfSize:12];
    _status.frame = NSMakeRect(16, frame.size.height - 43, frame.size.width - 32, 37);
    _status.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
    [root addSubview:_status];

    _retry = [NSButton buttonWithTitle:L(@"changelog.retry") target:self action:@selector(retry:)];
    _history = [NSButton buttonWithTitle:L(@"changelog.history") target:self action:@selector(showHistory:)];
    _installed = [NSButton buttonWithTitle:L(@"changelog.current") target:self action:@selector(showInstalled:)];
    _newest = [NSButton buttonWithTitle:L(@"changelog.newest") target:self action:@selector(showNewest:)];
    CGFloat x = 12;
    for (NSButton *button in @[_newest, _installed, _history, _retry]) {
        [button sizeToFit];
        button.frame = NSMakeRect(x, frame.size.height - headerH + 4, button.frame.size.width + 6, 26);
        button.autoresizingMask = NSViewMaxXMargin | NSViewMinYMargin;
        [root addSubview:button];
        x = NSMaxX(button.frame) + 5;
    }
    NSButton *guide = [NSButton buttonWithTitle:L(@"changelog.upgradeGuide") target:self action:@selector(openUpgradeGuide:)];
    NSButton *releases = [NSButton buttonWithTitle:L(@"changelog.releasesPage") target:self action:@selector(openReleasesPage:)];
    NSButton *web = [NSButton buttonWithTitle:L(@"changelog.web") target:self action:@selector(openChangelog:)];
    x = 12;
    for (NSButton *button in @[guide, releases, web]) {
        [button sizeToFit];
        button.frame = NSMakeRect(x, 9, button.frame.size.width + 6, 26);
        button.autoresizingMask = NSViewMaxXMargin | NSViewMaxYMargin;
        [root addSubview:button];
        x = NSMaxX(button.frame) + 5;
    }
    _restart = [NSButton buttonWithTitle:L(@"changelog.restartToUpdate")
                                   target:self action:@selector(restartToUpdate:)];
    [_restart sizeToFit];
    CGFloat width = _restart.frame.size.width + 6;
    _restart.frame = NSMakeRect(frame.size.width - width - 12, 9, width, 26);
    _restart.autoresizingMask = NSViewMinXMargin | NSViewMaxYMargin;
    [root addSubview:_restart];
    _panel.contentMinSize = NSMakeSize(MAX(610, x + width + 12), 300);
    [_panel center];
}

- (void)showChangelogPanel {
    [self ensurePanel];
    if (!_snapshot && _state == PianoUpdateStateIdle) [self checkNow];
    [self refreshPanelText];
    [_panel makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
}

- (void)openChangelog:(id)sender {
    (void)sender;
    NSString *file = isChineseLocalization() ? @"CHANGELOG.md" : @"CHANGELOG.en.md";
    [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:[kProjectBase stringByAppendingString:file]]];
}

- (void)openUpgradeGuide:(id)sender {
    (void)sender;
    NSURLComponents *comp = [[NSURLComponents alloc] init];
    comp.scheme = @"https";
    comp.host = @"github.com";
    if (isChineseLocalization()) {
        comp.path = @"/" @PIANO_PROJECT_REPO @"/blob/" @PIANO_BRANCH @"/docs/INSTALL.md";
        comp.fragment = @"升级";
    } else {
        comp.path = @"/" @PIANO_PROJECT_REPO @"/blob/" @PIANO_BRANCH @"/docs/INSTALL.en.md";
        comp.fragment = @"upgrade";
    }
    if (comp.URL) [[NSWorkspace sharedWorkspace] openURL:comp.URL];
}

- (void)openReleasesPage:(id)sender {
    (void)sender;
    NSURL *url = [NSURL URLWithString:kReleasesWebURL];
    if (url) [[NSWorkspace sharedWorkspace] openURL:url];
}

@end
