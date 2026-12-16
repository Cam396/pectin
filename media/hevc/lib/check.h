// Kernel side check of a command FIFO that came from user space. It shares no
// code with the parser and trusts nothing but its own copies of the arguments.
#ifndef HEVCFE_CHECK_H
#define HEVCFE_CHECK_H
#include "hevcfe.h"
// fifo must already be a private copy or mapped read-only for the client:
// checking shared memory proves nothing.
// On success every bitstream read lies inside b->bitstream, every register is
// a known one in the known order, all coordinates lie inside the
// picture, progress is strictly forward and the last command waits for the
// last CTB. It does not prove that the bitstream itself is decodable.
bool hfe_check_fifo(const struct hfe_picture *p, const struct hfe_buffers *b, const uint64_t *fifo);
#endif
