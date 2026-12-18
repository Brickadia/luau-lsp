#pragma once

#include <cstdio>
#include <memory>

#include "Transport.hpp"

class StdioTransport : public Transport
{
public:
    explicit StdioTransport(FILE* output = nullptr, bool ownsOutput = false);
    ~StdioTransport() override;

    /// Duplicates stdout for exclusive JSON-RPC output and redirects fd 1 to stderr so stray stdout writes cannot inject frames.
    static std::unique_ptr<StdioTransport> createIsolated();

    void send(const std::string& data) override;
    void read(char* buffer, unsigned int length) override;
    bool readLine(std::string& output) override;

private:
    FILE* output = nullptr;
    bool ownsOutput = false;
};
