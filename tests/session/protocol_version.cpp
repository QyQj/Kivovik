module;
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QSslConfiguration>
#include <QSslSocket>

module kivovik.session;

import :identity;
import :state;
import std;

extern "C" void checkLegacyVideoProtocol(kivovik::Session& host, std::uint16_t port)
{
    using namespace std::chrono_literals;
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, "Kivovik", "legacy-protocol-test");
    const auto identity = kivovik::loadIdentity(settings);
    auto config = QSslConfiguration::defaultConfiguration();
    config.setLocalCertificate(identity.certificate);
    config.setPrivateKey(identity.key);
    QSslSocket legacy;
    legacy.setSslConfiguration(config);
    QObject::connect(&legacy, &QSslSocket::sslErrors, &legacy, [&] { legacy.ignoreSslErrors(); });
    legacy.connectToHostEncrypted("127.0.0.1", port);
    bool advertised = false;
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < deadline) {
        QCoreApplication::processEvents();
        host.update();
        if (advertised && host.status().state == kivovik::SessionState::idle
            && host.status().message.find(L"两端版本不一致") != std::wstring::npos) return;
        if (!advertised && legacy.isEncrypted() && legacy.canReadLine()) {
            const auto hello = QJsonDocument::fromJson(legacy.readLine()).object();
            if (hello.value("version").toInt() != kivovik::streamSessionVersion) break;
            const QJsonObject previous{{"type", "hello"}, {"version", kivovik::streamSessionVersion - 1}, {"name", "Legacy protocol test"},
                                       {"commit", QString(64, QChar('0'))}};
            legacy.write(QJsonDocument(previous).toJson(QJsonDocument::Compact) + '\n');
            advertised = true;
        }
        std::this_thread::sleep_for(1ms);
    }
    throw std::runtime_error("Reject a previous-version peer during the encrypted hello exchange");
}
