#ifndef XRUDP_INTERNAL_TRANSMIT_H
#define XRUDP_INTERNAL_TRANSMIT_H

#include <xrudp/transmit.h>

/* The session describes and copies under the same serialized owner. It can
 * trim the descriptor for connection credit before pacing and packet admission. */
xrudpresult xrudp__transmit_describe(const xrudptransmit* transmit, bool probe,
	size_t capacity, xrudptransmitframe* frame);
void xrudp__transmit_copy(const xrudptransmit* transmit, uint64_t offset,
	void* output, size_t size);

#endif
