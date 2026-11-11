#include "aac.h"

namespace fa {

std::unique_ptr<AacCore> make_aac_core()
{
    return make_aac_fdk();
}

}
