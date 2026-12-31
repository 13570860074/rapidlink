#include "envelope.h"
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    std::vector<uint8_t> fromHex(const std::string &hex)
    {
        std::vector<uint8_t> bytes;
        if (hex != "-")
        {
            for (size_t i = 0; i < hex.size(); i += 2)
            {
                bytes.push_back(static_cast<uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
            }
        }
        return bytes;
    }

    bool checkVector(const std::string &line)
    {
        std::istringstream row(line);
        std::string name, payloadHex, wireHex;
        row >> name;
        envelope_t decoded = {};
        if (name[0] == '!')
        {
            row >> wireHex;
            const auto wire = fromHex(wireHex);
            return !wire.empty() && !envelope_decode(wire.data(), static_cast<uint32_t>(wire.size()), &decoded);
        }

        envelope_t input = {};
        input.version = 1;
        if (!(row >> input.type >> input.ctrl >> input.id >> input.seq >> input.causalityId >> input.reserved >>
              input.flag >> payloadHex >> wireHex))
        {
            return false;
        }
        const auto payload = fromHex(payloadHex);
        const auto wire = fromHex(wireHex);
        input.payload = payload.data();
        input.payloadLen = static_cast<uint32_t>(payload.size());
        const auto size = static_cast<uint32_t>(wire.size());
        uint8_t *frame = nullptr;
        uint32_t written = 0;
        const bool matches =
            envelope_encode(&input, frame, &written) && written == size && std::memcmp(frame, wire.data(), size) == 0;
        delete[] frame;

        if (!matches || !envelope_decode(wire.data(), size, &decoded))
        {
            return false;
        }
        return decoded.version == input.version && decoded.type == input.type && decoded.ctrl == input.ctrl &&
               decoded.id == input.id && decoded.seq == input.seq && decoded.causalityId == input.causalityId &&
               decoded.reserved == input.reserved && decoded.flag == input.flag &&
               decoded.payloadLen == input.payloadLen &&
               decoded.payload == (payload.empty() ? nullptr : wire.data() + ENVELOPE_HEADER_SIZE_VERSION1);
    }
} // namespace

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        return 1;
    }
    std::ifstream file(argv[1]);
    std::string line;
    int count = 0;
    while (std::getline(file, line))
    {
        if (line.empty() || line[0] == '#')
        {
            continue;
        }
        if (!checkVector(line))
        {
            std::fprintf(stderr, "Envelope vector failed: %s\n", line.c_str());
            return 1;
        }
        ++count;
    }
    return file.eof() && count > 0 ? 0 : 1;
}
