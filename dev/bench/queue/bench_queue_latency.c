#include "bench_queue.h"
#include <math.h>



/* 入队时间的地址标识一条消息，出队时间在同一位置记录。 */
typedef struct {
	uint64_t* EnqueueNs;
	uint64_t* DequeueNs;
	bool MultiConsumer;
} __bench_latency_data;



/* 保存一组延迟样本的汇总指标。 */
typedef struct {
	uint64_t iElapsedNs;
	uint64_t iItemCount;
	double fAvgUs;
	double fP50Us;
	double fP95Us;
	double fP99Us;
} __bench_latency_metrics;



/* 保存 MPMC 消费者分配的公平性指标。 */
typedef struct {
	uint64_t iMinItems;
	uint64_t iMaxItems;
	double fSpreadPct;
	double fMaxToMinRatio;
} __bench_fairness_metrics;



/* 排序延迟样本并生成平均值和关键分位数。 */
static int __benchFinalizeLatencyMetrics(
	uint64_t* arrLatencyNs,
	uint32_t iCount,
	uint64_t iElapsedNs,
	__bench_latency_metrics* pMetrics
)
{
	long double fSumNs = 0.0;
	uint32_t i;

	if (
		(arrLatencyNs == NULL) ||
		(pMetrics == NULL) ||
		(iCount == 0u)
	) {
		return 1;
	}

	for ( i = 0; i < iCount; ++i ) {
		fSumNs += (long double)arrLatencyNs[i];
	}

	qsort(arrLatencyNs, iCount, sizeof(uint64_t), xbenchCompareU64);

	memset(pMetrics, 0, sizeof(*pMetrics));
	pMetrics->iElapsedNs = iElapsedNs;
	pMetrics->iItemCount = iCount;
	pMetrics->fAvgUs = (double)(fSumNs / (long double)iCount / 1000.0);
	pMetrics->fP50Us = xbenchPercentileUs(arrLatencyNs, iCount, 0.50);
	pMetrics->fP95Us = xbenchPercentileUs(arrLatencyNs, iCount, 0.95);
	pMetrics->fP99Us = xbenchPercentileUs(arrLatencyNs, iCount, 0.99);
	return 0;
}



/* 根据每个消费者的处理数量计算负载离散程度。 */
static void __benchComputeFairnessMetrics(
	const uint64_t* arrCounts,
	uint32_t iCount,
	uint64_t iTotalCount,
	__bench_fairness_metrics* pMetrics
)
{
	uint64_t iMinItems = 0u;
	uint64_t iMaxItems = 0u;
	double fIdeal = 0.0;
	double fSpreadPct = 0.0;
	uint32_t i;

	if ( pMetrics == NULL ) {
		return;
	}

	memset(pMetrics, 0, sizeof(*pMetrics));
	if ( (arrCounts == NULL) || (iCount == 0u) ) {
		return;
	}

	iMinItems = arrCounts[0];
	iMaxItems = arrCounts[0];
	fIdeal = (double)iTotalCount / (double)iCount;

	for ( i = 0; i < iCount; ++i ) {
		double fDeviationPct;

		if ( arrCounts[i] < iMinItems ) {
			iMinItems = arrCounts[i];
		}
		if ( arrCounts[i] > iMaxItems ) {
			iMaxItems = arrCounts[i];
		}
		if ( fIdeal <= 0.0 ) {
			continue;
		}
		fDeviationPct = fabs(((double)arrCounts[i] - fIdeal) / fIdeal) * 100.0;
		if ( fDeviationPct > fSpreadPct ) {
			fSpreadPct = fDeviationPct;
		}
	}

	pMetrics->iMinItems = iMinItems;
	pMetrics->iMaxItems = iMaxItems;
	pMetrics->fSpreadPct = fSpreadPct;
	pMetrics->fMaxToMinRatio = iMinItems == 0u ?
		0.0 :
		((double)iMaxItems / (double)iMinItems);
}



/* 一条消息独占一对时间戳。只有未发布的后缀允许在重试时重新计时。 */
static bool __benchLatencyProducer(xbenchjob* pJob)
{
	__bench_latency_data* pData = (__bench_latency_data*)pJob->Data;
	uint64_t* pTimes = pData->EnqueueNs + pJob->Base;
	uint32 iIndex = 0;

	if ( !pJob->BatchSize ) {
		for ( ; iIndex < pJob->Count; iIndex++ ) {
			uint64_t* pMsg = &pTimes[iIndex];

			for ( ;; ) {
				xqueueresult Result;

				*pMsg = xbenchNowNs();
				Result = pData->MultiConsumer ?
					xrtMPMCQueueTryPush(pJob->Queue, pMsg) :
					xrtMPSCQueueTryPush(pJob->Queue, pMsg);
				if ( Result == XQUEUE_OK ) break;
				if ( (Result != XQUEUE_FULL) || !__benchRetry(pJob) ) return false;
			}
		}
		return true;
	}

	while ( iIndex < pJob->Count ) {
		uint32 iRemain = pJob->Count - iIndex;
		uint32 iChunk = iRemain < pJob->BatchSize ? iRemain : pJob->BatchSize;
		size_t iOffset = 0;

		for ( uint32 i = 0; i < iChunk; i++ ) {
			pJob->Items[i] = &pTimes[iIndex + i];
		}
		while ( iOffset < iChunk ) {
			xqueuebatchresult Batch;
			uint64_t iNow = xbenchNowNs();

			for ( size_t i = iOffset; i < iChunk; i++ ) {
				pTimes[iIndex + i] = iNow;
			}
			Batch = pData->MultiConsumer ?
				xrtMPMCQueuePushBatch(pJob->Queue, pJob->Items + iOffset, iChunk - iOffset) :
				xrtMPSCQueuePushBatch(pJob->Queue, pJob->Items + iOffset, iChunk - iOffset);
			if ( Batch.Result == XQUEUE_OK ) {
				if ( !Batch.Count || (Batch.Count > iChunk - iOffset) ) return false;
				iOffset += Batch.Count;
			} else if ( (Batch.Result != XQUEUE_FULL) || !__benchRetry(pJob) ) {
				return false;
			}
		}
		iIndex += iChunk;
	}
	return true;
}



/* 在取出后记录时间，按消息保存样本，不在消费路径争用共享下标。 */
static bool __benchLatencyConsumer(xbenchjob* pJob)
{
	const __bench_latency_data* pData = (const __bench_latency_data*)pJob->Data;
	uint64 iConsumed = 0;

	for ( ;; ) {
		ptr pItem;
		xqueueresult Result;
		size_t iCount;
		ptr* pItems;

		if ( !pJob->BatchSize ) {
			Result = pData->MultiConsumer ?
				xrtMPMCQueueTryPop(pJob->Queue, &pItem) :
				xrtMPSCQueueTryPop(pJob->Queue, &pItem);
			pItems = &pItem;
			iCount = 1;
		} else {
			xqueuebatchresult Batch = pData->MultiConsumer ?
				xrtMPMCQueuePopBatch(pJob->Queue, pJob->Items, pJob->BatchSize) :
				xrtMPSCQueuePopBatch(pJob->Queue, pJob->Items, pJob->BatchSize);

			Result = Batch.Result;
			pItems = pJob->Items;
			iCount = Batch.Count;
			if ( iCount > pJob->BatchSize ) return false;
		}
		if ( Result == XQUEUE_OK ) {
			uint64_t iNow = xbenchNowNs();

			if ( !iCount ) return false;
			for ( size_t i = 0; i < iCount; i++ ) {
				uint64_t* pMsg = (uint64_t*)pItems[i];

				if ( !pMsg ) return false;
				pData->DequeueNs[pMsg - pData->EnqueueNs] = iNow;
			}
			iConsumed += iCount;
		} else if ( Result == XQUEUE_CLOSED ) {
			pJob->Consumed = iConsumed;
			return true;
		} else if ( (Result != XQUEUE_EMPTY) || !__benchRetry(pJob) ) {
			return false;
		}
	}
}



/* 全部线程退出后逐条校验样本，缺失、未发布或时钟倒退均拒绝出报告。 */
static int __benchRunLatency(
	xbenchqueue Kind,
	uint32 iCapacity,
	uint32 iProducers,
	uint32 iConsumers,
	uint32 iCount,
	uint32 iBatchSize,
	__bench_latency_metrics* pMetrics,
	__bench_fairness_metrics* pFairness
)
{
	__bench_latency_data Data;
	xbenchplan Plan = { Kind, __benchLatencyProducer, __benchLatencyConsumer, &Data, NULL };
	uint64_t iElapsed;
	uint32 iTotal;
	int iResult = 1;

	if ( !iConsumers || !xbenchCountProductU32(iProducers, iCount, &iTotal) ) return 1;
	Data.MultiConsumer = Kind == BENCH_MPMC;
	Data.EnqueueNs = (uint64_t*)calloc(iTotal, sizeof(uint64_t));
	Data.DequeueNs = (uint64_t*)calloc(iTotal, sizeof(uint64_t));
	if ( pFairness ) Plan.ConsumerCounts = (uint64_t*)calloc(iConsumers, sizeof(uint64_t));
	if ( !Data.EnqueueNs || !Data.DequeueNs || (pFairness && !Plan.ConsumerCounts) ) goto cleanup;

	if ( __benchExecute(&Plan, iCapacity, iProducers, iConsumers, iCount,
		 iBatchSize > 1u ? iBatchSize : 0u, &iElapsed) ) goto cleanup;
	for ( uint32 i = 0; i < iTotal; i++ ) {
		if ( !Data.EnqueueNs[i] || Data.DequeueNs[i] < Data.EnqueueNs[i] ) goto cleanup;
		Data.DequeueNs[i] -= Data.EnqueueNs[i];
	}
	if ( pFairness ) {
		__benchComputeFairnessMetrics(Plan.ConsumerCounts, iConsumers, iTotal, pFairness);
	}
	iResult = __benchFinalizeLatencyMetrics(Data.DequeueNs, iTotal, iElapsed, pMetrics);

cleanup:
	free(Plan.ConsumerCounts);
	free(Data.DequeueNs);
	free(Data.EnqueueNs);
	return iResult;
}



/* 解析测量矩阵并依次输出所有队列延迟与公平性指标。 */
int main(int argc, char** argv)
{
	uint32_t iItemsPerProducer = xbenchArgU32(argc, argv, 1, 100000u);
	uint32_t iCapacity = xbenchArgU32(argc, argv, 2, 4096u);
	uint32_t iMpscProducers = xbenchArgU32(argc, argv, 3, 4u);
	uint32_t iMpmcProducers = xbenchArgU32(argc, argv, 4, 4u);
	uint32_t iMpmcConsumers = xbenchArgU32(argc, argv, 5, 4u);
	uint32_t iBatchSize = xbenchArgU32(argc, argv, 6, 32u);
	__bench_latency_metrics tMpscSingle;
	__bench_latency_metrics tMpscBatch;
	__bench_latency_metrics tMpmcSingle;
	__bench_latency_metrics tMpmcBatch;
	__bench_fairness_metrics tMpmcSingleFairness;
	__bench_fairness_metrics tMpmcBatchFairness;

	memset(&tMpscSingle, 0, sizeof(tMpscSingle));
	memset(&tMpscBatch, 0, sizeof(tMpscBatch));
	memset(&tMpmcSingle, 0, sizeof(tMpmcSingle));
	memset(&tMpmcBatch, 0, sizeof(tMpmcBatch));
	memset(&tMpmcSingleFairness, 0, sizeof(tMpmcSingleFairness));
	memset(&tMpmcBatchFairness, 0, sizeof(tMpmcBatchFairness));

	if ( iItemsPerProducer == 0u ) {
		iItemsPerProducer = 100000u;
	}
	if ( iCapacity == 0u ) {
		iCapacity = 4096u;
	}
	if ( iMpscProducers == 0u ) {
		iMpscProducers = 4u;
	}
	if ( iMpmcProducers == 0u ) {
		iMpmcProducers = 4u;
	}
	if ( iMpmcConsumers == 0u ) {
		iMpmcConsumers = 4u;
	}
	if ( iBatchSize == 0u ) {
		iBatchSize = 32u;
	}

	printf("xrt queue bench bench_queue_latency\n");
	printf("items_per_producer=%" PRIu32 "\n", iItemsPerProducer);
	printf("capacity=%" PRIu32 "\n", iCapacity);
	printf("mpsc_producers=%" PRIu32 "\n", iMpscProducers);
	printf("mpmc_producers=%" PRIu32 "\n", iMpmcProducers);
	printf("mpmc_consumers=%" PRIu32 "\n", iMpmcConsumers);
	printf("batch_size=%" PRIu32 "\n", iBatchSize);

	xbenchApplyCpuPinFromEnv();

	if (
		__benchRunLatency(
			BENCH_MPSC,
			iCapacity,
			iMpscProducers,
			1u,
			iItemsPerProducer,
			1u,
			&tMpscSingle,
			NULL
		) != 0
	) {
		fprintf(stderr, "mpsc single latency bench failed\n");
		return 2;
	}
	if (
		__benchRunLatency(
			BENCH_MPSC,
			iCapacity,
			iMpscProducers,
			1u,
			iItemsPerProducer,
			iBatchSize,
			&tMpscBatch,
			NULL
		) != 0
	) {
		fprintf(stderr, "mpsc batch latency bench failed\n");
		return 3;
	}
	if (
		__benchRunLatency(
			BENCH_MPMC,
			iCapacity,
			iMpmcProducers,
			iMpmcConsumers,
			iItemsPerProducer,
			1u,
			&tMpmcSingle,
			&tMpmcSingleFairness
		) != 0
	) {
		fprintf(stderr, "mpmc single latency bench failed\n");
		return 4;
	}
	if (
		__benchRunLatency(
			BENCH_MPMC,
			iCapacity,
			iMpmcProducers,
			iMpmcConsumers,
			iItemsPerProducer,
			iBatchSize,
			&tMpmcBatch,
			&tMpmcBatchFairness
		) != 0
	) {
		fprintf(stderr, "mpmc batch latency bench failed\n");
		return 5;
	}

	xbenchPrintMetricU64("mpsc_latency_single_items", tMpscSingle.iItemCount);
	xbenchPrintMetricU64("mpsc_latency_single_elapsed_ns", tMpscSingle.iElapsedNs);
	xbenchPrintMetricDouble("mpsc_latency_single_avg_us", tMpscSingle.fAvgUs);
	xbenchPrintMetricDouble("mpsc_latency_single_p50_us", tMpscSingle.fP50Us);
	xbenchPrintMetricDouble("mpsc_latency_single_p95_us", tMpscSingle.fP95Us);
	xbenchPrintMetricDouble("mpsc_latency_single_p99_us", tMpscSingle.fP99Us);

	xbenchPrintMetricU64("mpsc_latency_batch_size", iBatchSize);
	xbenchPrintMetricU64("mpsc_latency_batch_items", tMpscBatch.iItemCount);
	xbenchPrintMetricU64("mpsc_latency_batch_elapsed_ns", tMpscBatch.iElapsedNs);
	xbenchPrintMetricDouble("mpsc_latency_batch_avg_us", tMpscBatch.fAvgUs);
	xbenchPrintMetricDouble("mpsc_latency_batch_p50_us", tMpscBatch.fP50Us);
	xbenchPrintMetricDouble("mpsc_latency_batch_p95_us", tMpscBatch.fP95Us);
	xbenchPrintMetricDouble("mpsc_latency_batch_p99_us", tMpscBatch.fP99Us);

	xbenchPrintMetricU64("mpmc_latency_single_items", tMpmcSingle.iItemCount);
	xbenchPrintMetricU64("mpmc_latency_single_elapsed_ns", tMpmcSingle.iElapsedNs);
	xbenchPrintMetricDouble("mpmc_latency_single_avg_us", tMpmcSingle.fAvgUs);
	xbenchPrintMetricDouble("mpmc_latency_single_p50_us", tMpmcSingle.fP50Us);
	xbenchPrintMetricDouble("mpmc_latency_single_p95_us", tMpmcSingle.fP95Us);
	xbenchPrintMetricDouble("mpmc_latency_single_p99_us", tMpmcSingle.fP99Us);
	xbenchPrintMetricU64("mpmc_latency_single_consumer_min_items", tMpmcSingleFairness.iMinItems);
	xbenchPrintMetricU64("mpmc_latency_single_consumer_max_items", tMpmcSingleFairness.iMaxItems);
	xbenchPrintMetricDouble("mpmc_latency_single_consumer_spread_pct", tMpmcSingleFairness.fSpreadPct);
	xbenchPrintMetricDouble("mpmc_latency_single_consumer_max_to_min", tMpmcSingleFairness.fMaxToMinRatio);

	xbenchPrintMetricU64("mpmc_latency_batch_size", iBatchSize);
	xbenchPrintMetricU64("mpmc_latency_batch_items", tMpmcBatch.iItemCount);
	xbenchPrintMetricU64("mpmc_latency_batch_elapsed_ns", tMpmcBatch.iElapsedNs);
	xbenchPrintMetricDouble("mpmc_latency_batch_avg_us", tMpmcBatch.fAvgUs);
	xbenchPrintMetricDouble("mpmc_latency_batch_p50_us", tMpmcBatch.fP50Us);
	xbenchPrintMetricDouble("mpmc_latency_batch_p95_us", tMpmcBatch.fP95Us);
	xbenchPrintMetricDouble("mpmc_latency_batch_p99_us", tMpmcBatch.fP99Us);
	xbenchPrintMetricU64("mpmc_latency_batch_consumer_min_items", tMpmcBatchFairness.iMinItems);
	xbenchPrintMetricU64("mpmc_latency_batch_consumer_max_items", tMpmcBatchFairness.iMaxItems);
	xbenchPrintMetricDouble("mpmc_latency_batch_consumer_spread_pct", tMpmcBatchFairness.fSpreadPct);
	xbenchPrintMetricDouble("mpmc_latency_batch_consumer_max_to_min", tMpmcBatchFairness.fMaxToMinRatio);

	return 0;
}
