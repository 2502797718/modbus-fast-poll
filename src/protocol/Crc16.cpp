#include "protocol/Crc16.h"

#include <array>

namespace {

// 启动时生成一次查表（256 项），运行期逐字节查表
const std::array<quint16, 256>& crcTable()
{
    static const std::array<quint16, 256> table = []() {
        std::array<quint16, 256> t{};
        for (int i = 0; i < 256; ++i) {
            quint16 crc = static_cast<quint16>(i);
            for (int bit = 0; bit < 8; ++bit) {
                if (crc & 0x0001u)
                    crc = static_cast<quint16>((crc >> 1) ^ 0xA001u);
                else
                    crc = static_cast<quint16>(crc >> 1);
            }
            t[static_cast<size_t>(i)] = crc;
        }
        return t;
    }();
    return table;
}

} // namespace

quint16 modbusCrc16(const quint8* data, int len)
{
    const auto& table = crcTable();
    quint16 crc = 0xFFFFu;
    for (int i = 0; i < len; ++i) {
        const quint8 idx = static_cast<quint8>((crc ^ data[i]) & 0xFFu);
        crc = static_cast<quint16>((crc >> 8) ^ table[idx]);
    }
    return crc;
}

void appendCrc(QByteArray& adu)
{
    const quint16 crc = modbusCrc16(reinterpret_cast<const quint8*>(adu.constData()), adu.size());
    adu.append(static_cast<char>(crc & 0xFFu));
    adu.append(static_cast<char>((crc >> 8) & 0xFFu));
}

bool crcValid(const QByteArray& adu)
{
    if (adu.size() < 3)
        return false;
    const int payloadLen = adu.size() - 2;
    const quint16 crc = modbusCrc16(reinterpret_cast<const quint8*>(adu.constData()), payloadLen);
    const quint16 expected = static_cast<quint16>(static_cast<quint8>(adu.at(payloadLen)) |
                                                  (static_cast<quint16>(static_cast<quint8>(adu.at(payloadLen + 1))) << 8));
    return crc == expected;
}
