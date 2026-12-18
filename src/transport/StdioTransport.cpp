#include "LSP/Transport/StdioTransport.hpp"

#include <iostream>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

StdioTransport::StdioTransport(FILE* output, bool ownsOutput)
    : output(output ? output : stdout)
    , ownsOutput(ownsOutput && output != nullptr)
{
}

StdioTransport::~StdioTransport()
{
    if (ownsOutput && output)
        std::fclose(output);
}

std::unique_ptr<StdioTransport> StdioTransport::createIsolated()
{
    std::fflush(stdout);
    std::cout.flush();

#ifdef _WIN32
    int protocolFd = _dup(_fileno(stdout));
    if (protocolFd != -1)
    {
        _setmode(protocolFd, _O_BINARY);
        if (FILE* protocolOut = _fdopen(protocolFd, "wb"))
        {
            _dup2(_fileno(stderr), _fileno(stdout));
            return std::make_unique<StdioTransport>(protocolOut, /* ownsOutput = */ true);
        }
        _close(protocolFd);
    }
#else
    int protocolFd = dup(STDOUT_FILENO);
    if (protocolFd != -1)
    {
        if (FILE* protocolOut = fdopen(protocolFd, "wb"))
        {
            dup2(STDERR_FILENO, STDOUT_FILENO);
            return std::make_unique<StdioTransport>(protocolOut, /* ownsOutput = */ true);
        }
        close(protocolFd);
    }
#endif

    return std::make_unique<StdioTransport>();
}

void StdioTransport::send(const std::string& data)
{
    if (output)
    {
        std::fwrite(data.data(), 1, data.size(), output);
        std::fflush(output);
    }
    else
    {
        std::cout << data;
        std::cout.flush();
    }
}

void StdioTransport::read(char* buffer, unsigned int length)
{
    std::cin.read(buffer, length);
}

bool StdioTransport::readLine(std::string& output)
{
    if (!std::cin)
        return false;
    std::getline(std::cin, output);
    return true;
}