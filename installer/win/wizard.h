#pragma once
#include <string>

namespace fd::inst {

struct WizardArgs {
    std::string data, release_dir, feed, folder, gpt, version;
};

int wizard_main(const WizardArgs& args);

}
