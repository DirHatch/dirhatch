// SPDX-License-Identifier: MPL-2.0

#include "framing.h"

#include <QTest>
#include <QtEndian>

using dirhatch::encodeFrame;
using dirhatch::FrameDecoder;
using dirhatch::MaxFrameSize;

class TestFraming : public QObject
{
    Q_OBJECT

private slots:
    void decodesFramesSplitAcrossReads()
    {
        const QByteArray stream = encodeFrame("hello") + encodeFrame({}) + encodeFrame("world!");
        FrameDecoder decoder;
        QList<QByteArray> frames;
        // Feed one byte at a time, like a slow pipe.
        for (char byte : stream) {
            decoder.append(QByteArray(1, byte));
            while (const auto frame = decoder.next())
                frames.append(*frame);
        }
        QCOMPARE(frames, (QList<QByteArray>{"hello", "", "world!"}));
        QVERIFY(!decoder.hasError());
    }

    void waitsForCompleteFrame()
    {
        FrameDecoder decoder;
        decoder.append(encodeFrame("hello").first(6));
        QVERIFY(!decoder.next());
        QVERIFY(!decoder.hasError());
    }

    void rejectsTooLargeFrame()
    {
        QByteArray header(4, Qt::Uninitialized);
        qToBigEndian<quint32>(quint32(MaxFrameSize + 1), header.data());
        FrameDecoder decoder;
        decoder.append(header);
        QVERIFY(!decoder.next());
        QVERIFY(decoder.hasError());
        decoder.append(encodeFrame("ignored"));
        QVERIFY(!decoder.next());
    }
};

QTEST_GUILESS_MAIN(TestFraming)
#include "tst_framing.moc"
