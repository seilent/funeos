#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "../board/board.h"

namespace fd {

constexpr uint64_t kBookFileMax = 1ull << 30;
constexpr uint32_t kEocdSearch = 65557;
constexpr uint32_t kCdMax = 1u << 20;
constexpr uint32_t kZipEntriesMax = 4096;
constexpr uint32_t kZipNameMax = 1024;
constexpr uint64_t kBookTotalMax = 64ull << 20;
constexpr uint32_t kInflateRatio = 100;
constexpr uint32_t kInflateFloor = 64u << 10;
constexpr uint32_t kContainerMax = 64u << 10;
constexpr uint32_t kOpfMax = 1u << 20;
constexpr uint32_t kNavMax = 1u << 20;
constexpr uint32_t kOpenBlobMax = 512u << 10;
constexpr uint32_t kSpineMax = 2048;
constexpr uint32_t kManifestMax = 4096;
constexpr uint32_t kTocMax = 4096;
constexpr uint32_t kTocDepth = 8;
constexpr uint32_t kXhtmlMax = 8u << 20;
constexpr size_t kRunsMax = (size_t)board::kReadRunsKb << 10;

constexpr uint32_t kXmlDepth = 128;
constexpr uint32_t kXmlName = 128;
constexpr uint32_t kXmlAttrs = 32;
constexpr uint32_t kXmlValue = 4u << 10;
constexpr uint32_t kXmlRefDigits = 8;

constexpr uint32_t kCssSheetMax = 512u << 10;
constexpr uint32_t kCssBookMax = 1u << 20;
constexpr uint32_t kCssRulesMax = 8192;
constexpr uint32_t kCssSelectorsMax = 16384;
constexpr uint32_t kCssRuleSelectors = 16;
constexpr uint32_t kCssParts = 4;
constexpr uint32_t kCssCompoundClasses = 8;
constexpr uint32_t kClassAttrMax = 16;
constexpr uint32_t kCssRuleDecls = 64;
constexpr uint32_t kCssAtDepth = 4;
constexpr uint32_t kCssBraceDepth = 16;
constexpr uint32_t kStyleAttrMax = 4u << 10;
constexpr uint32_t kDocLinks = 16;

constexpr int kEmQ = 64;
constexpr int kPctQ = 64;
constexpr int kIndentMin = -4 * kEmQ;
constexpr int kIndentMax = 8 * kEmQ;
constexpr int kMarginMin = -2 * kEmQ;
constexpr int kMarginMax = 8 * kEmQ;
constexpr int kPaddingMin = 0;
constexpr int kPaddingMax = 8 * kEmQ;
constexpr int kLineMin = kEmQ;
constexpr int kLineMax = 3 * kEmQ;
constexpr int kSpacingMin = -kEmQ / 4;
constexpr int kSpacingMax = kEmQ;
constexpr int kFontMin = kEmQ / 2;
constexpr int kFontMax = 2 * kEmQ;
constexpr int kBoxMin = kEmQ / 2;
constexpr int kBoxMax = 64 * kEmQ;
constexpr int kPctMin = -100 * kPctQ;
constexpr int kPctMax = 100 * kPctQ;
constexpr int kBoxPctMin = kPctQ;

constexpr int kAdvanceMinPx = 1;
constexpr uint32_t kLineUnits = 512;
constexpr uint32_t kPageUnits = 4096;
constexpr uint32_t kPagesMax = 32768;
constexpr uint32_t kPageIndexMax = 256u << 10;

constexpr uint32_t kInlineImagesMax = 1024;
constexpr uint32_t kIllustrationPxMax = 16u << 20;
constexpr uint32_t kImageHeadMax = 1u << 20;
constexpr size_t kImageBytesMax = std::max(kRunsMax, (size_t)2 << 20);

constexpr uint32_t kShownMax = 256;
constexpr uint32_t kLangField = 16;
constexpr uint32_t kTitleField = kShownMax;
constexpr uint32_t kCreatorField = kShownMax;

constexpr int64_t kShelfBudgetNs = 200000000;
constexpr int64_t kShelfReplyNs = 20000000;
constexpr int64_t kOpenBudgetNs = 1000000000;
constexpr int64_t kItemBudgetNs = 5000000000;
constexpr int64_t kImageBudgetNs = 2000000000;
constexpr int64_t kImageHeadsNs = 1000000000;
constexpr uint32_t kCpuCheckBytes = 64u << 10;
constexpr uint32_t kCpuCheckSteps = 4096;

}
