#define XRT_MODULE_JSONL_SCAN
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"

#if !defined(XRT_FEATURE_JSONL_SCAN) || !defined(XRT_FEATURE_JSON_SCAN) || \
	defined(XRT_FEATURE_JSONL_READ) || defined(XRT_FEATURE_JSON_READ) || \
	defined(XRT_FEATURE_VALUE) || defined(XRT_FEATURE_VALUE_CONTAINER)
	#error "JSONL scans must build without the DOM or Value runtime"
#endif

#include "../jsonl/test_jsonl_scan.c"
