// Compressed CHD discs are not supported on the 3DS (too slow): CUE/BIN only.
#include <stddef.h>
#include <libchdr/chd.h>
chd_error chd_open_file(FILE* f, int m, chd_file* p, chd_file** c) { (void)f; (void)m; (void)p; *c = NULL; return CHDERR_UNSUPPORTED_FORMAT; }
void chd_close(chd_file* c) { (void)c; }
const chd_header* chd_get_header(chd_file* c) { (void)c; return NULL; }
chd_error chd_read(chd_file* c, uint32_t h, void* b) { (void)c; (void)h; (void)b; return CHDERR_READ_ERROR; }
chd_error chd_get_metadata(chd_file* c, uint32_t t, uint32_t i, void* o, uint32_t l, uint32_t* r, uint32_t* rt, uint8_t* f) {
    (void)c; (void)t; (void)i; (void)o; (void)l; (void)r; (void)rt; (void)f; return CHDERR_METADATA_NOT_FOUND; }
