// SPDX-License-Identifier: MPL-2.0

#include "terminalscreen.h"

#include <QSignalSpy>
#include <QTest>

using dirhatch::TerminalScreen;

namespace {

QString screenLine(const TerminalScreen &screen, int row)
{
    const qint64 line = screen.screenTopLine() + row;
    return screen.text(line, 0, line, screen.cols());
}

QByteArray keyBytes(TerminalScreen &screen, int key, TerminalScreen::Modifiers modifiers,
                    const QString &text = {})
{
    QByteArray bytes;
    auto conn = QObject::connect(&screen, &TerminalScreen::output,
                                 [&](const QByteArray &data) { bytes += data; });
    screen.sendKey(key, modifiers, text);
    QObject::disconnect(conn);
    return bytes;
}

} // namespace

class TestTerminalScreen : public QObject
{
    Q_OBJECT

private slots:
    void writesTextAndMovesCursor()
    {
        TerminalScreen screen(5, 20);
        QSignalSpy changed(&screen, &TerminalScreen::changed);
        screen.write("hello\r\nworld");
        QCOMPARE(screenLine(screen, 0), "hello");
        QCOMPARE(screenLine(screen, 1), "world");
        QCOMPARE(screen.cursorRow(), 1);
        QCOMPARE(screen.cursorCol(), 5);
        QCOMPARE(changed.count(), 1);
    }

    void colorsAndAttributes()
    {
        TerminalScreen screen(5, 20);
        screen.write("\x1b[1;31mR\x1b[0m\x1b[38;2;10;20;30;48;5;21mX\x1b[0mn");
        const auto red = screen.cell(screen.screenTopLine(), 0);
        QVERIFY(red.bold);
        QVERIFY(!red.defaultFg);
        QVERIFY(qRed(red.fg) > 128 && qGreen(red.fg) < 128);
        const auto rgb = screen.cell(screen.screenTopLine(), 1);
        QCOMPARE(rgb.fg, qRgb(10, 20, 30));
        QVERIFY(!rgb.defaultBg);
        const auto plain = screen.cell(screen.screenTopLine(), 2);
        QVERIFY(plain.defaultFg && plain.defaultBg && !plain.bold);
    }

    void wideCharacters()
    {
        TerminalScreen screen(5, 20);
        screen.write("\xe4\xb8\xad"
                     "a"); // U+4E2D then "a"
        const qint64 top = screen.screenTopLine();
        QCOMPARE(screen.cell(top, 0).width, 2);
        QCOMPARE(screen.cell(top, 0).text, QString::fromUtf8("\xe4\xb8\xad"));
        QCOMPARE(screen.cell(top, 1).width, 0);
        QCOMPARE(screen.cell(top, 2).text, "a");
        QCOMPARE(screenLine(screen, 0), QString::fromUtf8("\xe4\xb8\xad"
                                                          "a"));
    }

    void scrollbackKeepsOldLines()
    {
        TerminalScreen screen(3, 10);
        for (int i = 0; i < 10; ++i)
            screen.write(QByteArray(i ? "\r\n" : "") + "L" + QByteArray::number(i));
        QCOMPARE(screen.scrollbackLines(), 7);
        QCOMPARE(screen.firstLine(), 0);
        QCOMPARE(screen.screenTopLine(), 7);
        QCOMPARE(screen.text(0, 0, 0, 10), "L0");
        QCOMPARE(screenLine(screen, 0), "L7");
        QCOMPARE(screen.text(5, 0, 8, 2), "L5\nL6\nL7\nL8");

        // Growing the window brings scrollback lines back onto the screen.
        screen.resize(5, 10);
        QCOMPARE(screen.scrollbackLines(), 5);
        QCOMPARE(screenLine(screen, 0), "L5");
    }

    void scrollbackIsLimited()
    {
        TerminalScreen screen(2, 10);
        const int lines = TerminalScreen::MaxScrollback + 50;
        QByteArray data;
        for (int i = 0; i < lines; ++i)
            data += "x\r\n";
        screen.write(data);
        QCOMPARE(screen.scrollbackLines(), TerminalScreen::MaxScrollback);
        QCOMPARE(screen.screenTopLine() - screen.firstLine(), TerminalScreen::MaxScrollback);
    }

    void keysBecomeBytes()
    {
        TerminalScreen screen(5, 20);
        QCOMPARE(keyBytes(screen, Qt::Key_Return, {}), "\r");
        QCOMPARE(keyBytes(screen, Qt::Key_Up, {}), "\x1b[A");
        QCOMPARE(keyBytes(screen, Qt::Key_C, TerminalScreen::Control, "\x03"), "\x03");
        QCOMPARE(keyBytes(screen, Qt::Key_C, TerminalScreen::Control), "\x03");
        QCOMPARE(keyBytes(screen, Qt::Key_X, TerminalScreen::Alt, "x"), "\x1bx");
        QCOMPARE(keyBytes(screen, Qt::Key_E, {}, QString::fromUtf8("\xc3\xa9")), "\xc3\xa9");
        QCOMPARE(keyBytes(screen, Qt::Key_Backspace, {}), "\x7f");
        QVERIFY(!screen.sendKey(Qt::Key_Shift, TerminalScreen::Shift, {}));
    }

    void pasteUsesBracketsOnlyWhenAsked()
    {
        TerminalScreen screen(5, 20);
        QSignalSpy output(&screen, &TerminalScreen::output);
        QVERIFY(!screen.bracketedPaste());
        screen.paste("a\nb");
        QCOMPARE(output.takeFirst().first().toByteArray(), "a\rb");
        QVERIFY(output.isEmpty());

        screen.write("\x1b[?2004h");
        QVERIFY(screen.bracketedPaste());
        screen.paste("a\r\nb\x1b[201~rm");
        QByteArray all;
        for (const auto &args : output)
            all += args.first().toByteArray();
        QCOMPARE(all, "\x1b[200~a\rbrm\x1b[201~");
    }

    void pasteCannotEndTheBracketsOrPressKeys()
    {
        TerminalScreen screen(5, 20);
        screen.write("\x1b[?2004h");
        QSignalSpy output(&screen, &TerminalScreen::output);
        // Removing the inner sequence leaves another one.
        screen.paste("a\x1b[2\x1b[201~01~b\x1b[20\x1b[200~1~\x03\x15\x7f\tc" +
                     QString(QChar(0x9b)) + "201~\n");
        QByteArray all;
        for (const auto &args : output)
            all += args.first().toByteArray();
        QCOMPARE(all, "\x1b[200~a[201~b\tc201~\r\x1b[201~");
    }

    void reportsFolderAndPromptMarks()
    {
        TerminalScreen screen(5, 20);
        QSignalSpy folder(&screen, &TerminalScreen::directoryReported);
        QSignalSpy started(&screen, &TerminalScreen::promptStarted);
        QSignalSpy ready(&screen, &TerminalScreen::promptReady);

        // Split across writes, like output arriving in pieces.
        screen.write("\x1b]7;file://my-host/tmp/dir%20with%20space-%C3");
        screen.write("%A9\x07\x1b]133;A\x07$ \x1b]133;B\x07");
        QCOMPARE(folder.count(), 1);
        QCOMPARE(folder.first().at(0).toString(), "my-host");
        QCOMPARE(folder.first().at(1).toString(),
                 QString::fromUtf8("/tmp/dir with space-\xc3\xa9"));
        QCOMPARE(started.count(), 1);
        QCOMPARE(started.first().first().toString(), "");
        QCOMPARE(ready.count(), 1);
        // The marks themselves are invisible.
        QCOMPARE(screenLine(screen, 0), "$");

        screen.write("\x1b]7;not a url\x07\x1b]7;http://host/x\x07");
        QCOMPARE(folder.count(), 1);

        screen.write("\x1b]133;A;dirhatch=zle\x07");
        QCOMPARE(started.last().first().toString(), "dirhatch=zle");

        QSignalSpy server(&screen, &TerminalScreen::serverRequested);
        screen.write("\x1b]6973;ssh;t0ken;bob%40example.org%3A2222\x07\x1b]6973;other\x07");
        screen.write("\x1b]6973;ssh;bob%40example.org\x07\x1b]6973;ssh;t0ken;\x07");
        QCOMPARE(server.count(), 1);
        QCOMPARE(server.first().at(0).toString(), "bob@example.org:2222");
        QCOMPARE(server.first().at(1).toString(), "t0ken");
    }

    void reportsUserAndLend()
    {
        TerminalScreen screen(5, 20);
        QSignalSpy user(&screen, &TerminalScreen::userReported);
        QSignalSpy lend(&screen, &TerminalScreen::lendOffered);
        QSignalSpy failed(&screen, &TerminalScreen::lendFailed);

        screen.write("\x1b]6973;user;0;r%C3%B6ot;4242\x07");
        QCOMPARE(user.count(), 1);
        QCOMPARE(user.first().at(0).toUInt(), 0u);
        QCOMPARE(user.first().at(1).toString(), QString::fromUtf8("r\xc3\xb6ot"));
        QCOMPARE(user.first().at(2).toLongLong(), 4242);
        // Broken reports are ignored.
        screen.write("\x1b]6973;user;x;root;1\x07\x1b]6973;user;0;root\x07");
        QCOMPARE(user.count(), 1);

        screen.write("\x1b]6973;lend;/tmp/dirhatch-lend.abc;0123abcd\x07");
        QCOMPARE(lend.count(), 1);
        QCOMPARE(lend.first().at(0).toString(), "/tmp/dirhatch-lend.abc");
        QCOMPARE(lend.first().at(1).toString(), "0123abcd");
        screen.write("\x1b]6973;lend-failed;no-sftp-server\x07");
        QCOMPARE(failed.count(), 1);
        QCOMPARE(failed.first().first().toString(), "no-sftp-server");
        QCOMPARE(screenLine(screen, 0), "");
    }

    void eraseLinesMovesTheRestUp()
    {
        TerminalScreen screen(5, 20);
        screen.write("one\r\ntwo\r\nthree\r\nfour");
        const qint64 top = screen.screenTopLine();
        screen.eraseLines(top + 1, top + 3);
        QCOMPARE(screenLine(screen, 0), "one");
        QCOMPARE(screenLine(screen, 1), "four");
        QCOMPARE(screenLine(screen, 2), "");
        QCOMPARE(screen.cursorRow(), 1);
        QCOMPARE(screen.cursorCol(), 4);
    }

    void eraseLinesAtTheTopDoesNotKeepThem()
    {
        TerminalScreen screen(5, 20);
        screen.write("one\r\ntwo\r\nthree");
        const qint64 top = screen.screenTopLine();
        screen.eraseLines(top, top + 2);
        QCOMPARE(screen.scrollbackLines(), 0);
        QCOMPARE(screen.screenTopLine(), top);
        QCOMPARE(screenLine(screen, 0), "three");
    }

    void eraseLinesDuringOutputWaitsForTheEnd()
    {
        // Like the bash panel sync: at the next prompt, erase the previous
        // prompt and the cd typed into it.
        TerminalScreen screen(6, 30);
        screen.write("$ ls\r\nfile\r\n");
        const qint64 promptLine = screen.cursorLine();
        connect(&screen, &TerminalScreen::promptStarted, &screen,
                [&] { screen.eraseLines(promptLine, screen.cursorLine()); });
        screen.write("$  cd -- '/tmp'\r\n\x1b]133;A\x07$ ");
        QCOMPARE(screenLine(screen, 0), "$ ls");
        QCOMPARE(screenLine(screen, 1), "file");
        QCOMPARE(screenLine(screen, 2), "$");
        QCOMPARE(screen.cursorRow(), 2);
        QCOMPARE(screen.cursorCol(), 2);
    }

    void ansiColorsOfTheTheme()
    {
        TerminalScreen screen(5, 20);
        screen.write("\x1b[31mR\x1b[0m\x1b[38;5;196mX\x1b[0mn");
        std::array<QRgb, 16> colors;
        colors.fill(qRgb(1, 2, 3));
        colors[1] = qRgb(200, 30, 40);
        screen.setAnsiColors(colors);
        // Text that is already there gets the new color too.
        const auto red = screen.cell(screen.screenTopLine(), 0);
        QCOMPARE(red.fg, qRgb(200, 30, 40));
        QVERIFY(red.ansiFg);
        // The other 240 colors do not change.
        const auto other = screen.cell(screen.screenTopLine(), 1);
        QCOMPARE(other.fg, qRgb(255, 0, 0));
        QVERIFY(!other.ansiFg);
        QVERIFY(!screen.cell(screen.screenTopLine(), 2).ansiFg);
    }

    void titleFromOsc()
    {
        TerminalScreen screen(5, 20);
        QSignalSpy title(&screen, &TerminalScreen::titleChanged);
        screen.write("\x1b]0;My title\x07");
        QCOMPARE(title.count(), 1);
        QCOMPARE(screen.title(), "My title");
    }
};

QTEST_GUILESS_MAIN(TestTerminalScreen)
#include "tst_terminalscreen.moc"
