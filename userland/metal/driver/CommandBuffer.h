// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#import "Queue.h"
#import "Submissions.h"

NS_ASSUME_NONNULL_BEGIN

@interface AdrenoCommandBuffer : _MTLCommandBuffer <MTLCommandBufferSPI, AdrenoWork> {
@public
    std::unique_ptr<Recording> _recording;
    bool _hasScheduledHandlers;                        // the client's, and the one that the base class presents in
}
- (instancetype)initWithQueue:(AdrenoQueue *)queue device:(AdrenoDevice *)device retainedReferences:(BOOL)retained;
@end

NS_ASSUME_NONNULL_END
