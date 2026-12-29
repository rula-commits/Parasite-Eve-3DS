// Two file calls that some 3DS libraries lack.
#include <fcntl.h>
#include <unistd.h>
__attribute__((weak)) int creat(const char* path, mode_t mode) { return open(path, O_WRONLY | O_CREAT | O_TRUNC, mode); }
__attribute__((weak)) int fdatasync(int fd) { return fsync(fd); }
