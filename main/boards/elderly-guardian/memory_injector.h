#pragma once

#include "tf_storage.h"

#include <string>

class MemoryInjector {
public:
    void Initialize(TfStorage* storage);
    std::string BuildMemoryPrompt();
    std::string BuildSystemPrompt();

private:
    TfStorage* storage_ = nullptr;
};
