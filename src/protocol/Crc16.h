#pragma once

#include <QByteArray>
#include <QtGlobal>

// Modbus CRC16：多项式 0xA001（反射），初值 0xFFFF，低字节在前
quint16 modbusCrc16(const quint8* data, int len);
void appendCrc(QByteArray& adu);
bool crcValid(const QByteArray& adu);
