#include "partro.h"

#include <linux/fs.h>
#include <sys/ioctl.h>

namespace fd {

int part_ro(int fd, int on) { return ioctl(fd, BLKROSET, &on); }

}
