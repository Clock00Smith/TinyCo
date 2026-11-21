#pragma once
#include <string>
#include <sys/mman.h>

class CoContext
{
public:
    CoContext() {}
    ~CoContext() {
        if (mapping_addr_ != 0) {
            ::munmap(mapping_addr_, map_size_);
        }
    }

public:
    void *stack_;
    void *caller_stack_;
    void *mapping_addr_;

    size_t stack_size_;
    size_t map_size_;
};