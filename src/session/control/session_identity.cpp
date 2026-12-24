module;
#include <windows.h>
#include <bcrypt.h>
#include <ncrypt.h>
#include <wincrypt.h>
#include <QCryptographicHash>
#include <QScopeGuard>
#include <QSettings>
#include <QSslCertificate>
#include <QSslKey>
#include <QUuid>

module kivovik.session:identity;

import std;

namespace kivovik {

struct Identity {
    QSslCertificate certificate;
    QSslKey key;
};

std::wstring machineName()
{
    wchar_t name[MAX_COMPUTERNAME_LENGTH + 1]{};
    DWORD length = MAX_COMPUTERNAME_LENGTH + 1;
    if (GetComputerNameW(name, &length)) return {name, length};
    return L"Windows";
}

QByteArray sha256(const QByteArray& bytes)
{
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
}

QByteArray secureRandom(qsizetype length)
{
    QByteArray data(length, Qt::Uninitialized);
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(data.data()), static_cast<ULONG>(length),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        return {};
    return data;
}

namespace {
QByteArray cryptLocal(QByteArray input, bool protect, bool machine = false)
{
    DATA_BLOB source{static_cast<DWORD>(input.size()), reinterpret_cast<BYTE*>(input.data())};
    DATA_BLOB result{};
    const auto resultOwner = qScopeGuard([&] {
        if (result.pbData) {
            SecureZeroMemory(result.pbData, result.cbData);
            LocalFree(result.pbData);
        }
        SecureZeroMemory(input.data(), static_cast<SIZE_T>(input.size()));
    });
    const bool success = protect
        ? CryptProtectData(&source, L"Kivovik device private key", nullptr, nullptr, nullptr,
                           CRYPTPROTECT_UI_FORBIDDEN | (machine ? CRYPTPROTECT_LOCAL_MACHINE : 0), &result) != 0
        : CryptUnprotectData(&source, nullptr, nullptr, nullptr, nullptr,
                             CRYPTPROTECT_UI_FORBIDDEN, &result) != 0;
    return success ? QByteArray(reinterpret_cast<const char*>(result.pbData), result.cbData) : QByteArray{};
}

Identity generateIdentity()
{
    NCRYPT_PROV_HANDLE provider = 0;
    NCRYPT_KEY_HANDLE key = 0;
    const auto keyOwner = qScopeGuard([&] {
        if (key) NCryptFreeObject(key);
        if (provider) NCryptFreeObject(provider);
    });
    DWORD keyBits = 2048;
    DWORD exportPolicy = NCRYPT_ALLOW_EXPORT_FLAG | NCRYPT_ALLOW_PLAINTEXT_EXPORT_FLAG;
    if (NCryptOpenStorageProvider(&provider, MS_KEY_STORAGE_PROVIDER, 0) != ERROR_SUCCESS
        || NCryptCreatePersistedKey(provider, &key, NCRYPT_RSA_ALGORITHM, nullptr, 0, 0) != ERROR_SUCCESS
        || NCryptSetProperty(key, NCRYPT_LENGTH_PROPERTY, reinterpret_cast<BYTE*>(&keyBits),
                             sizeof(keyBits), 0) != ERROR_SUCCESS
        || NCryptSetProperty(key, NCRYPT_EXPORT_POLICY_PROPERTY, reinterpret_cast<BYTE*>(&exportPolicy),
                             sizeof(exportPolicy), 0) != ERROR_SUCCESS
        || NCryptFinalizeKey(key, 0) != ERROR_SUCCESS)
        throw std::runtime_error("Windows could not generate the device key.");

    BYTE subject[128]{};
    DWORD subjectBytes = sizeof(subject);
    // Qt Schannel uses the certificate common name to attach the corresponding CNG key.
    const auto subjectName = L"CN=Kivovik-" + QUuid::createUuid().toString(QUuid::WithoutBraces).toStdWString();
    if (!CertStrToNameW(X509_ASN_ENCODING, subjectName.c_str(), CERT_X500_NAME_STR, nullptr,
                        subject, &subjectBytes, nullptr))
        throw std::runtime_error("Windows could not encode the certificate subject.");
    CERT_NAME_BLOB name{subjectBytes, subject};
    CRYPT_ALGORITHM_IDENTIFIER signingAlgorithm{const_cast<char*>(szOID_RSA_SHA256RSA), {}};
    SYSTEMTIME expires{};
    GetSystemTime(&expires);
    expires.wYear += 10;
    if (expires.wMonth == 2 && expires.wDay == 29) expires.wDay = 28;
    auto* certificate = CertCreateSelfSignCertificate(key, &name, CERT_CREATE_SELFSIGN_NO_KEY_INFO,
                                                       nullptr, &signingAlgorithm, nullptr, &expires, nullptr);
    if (!certificate)
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                "Windows could not sign the device certificate");
    const auto certOwner = qScopeGuard([&] { CertFreeCertificateContext(certificate); });

    DWORD blobLength = 0;
    if (NCryptExportKey(key, 0, LEGACY_RSAPRIVATE_BLOB, nullptr, nullptr, 0, &blobLength, 0) != ERROR_SUCCESS)
        throw std::runtime_error("Windows could not export the device key.");
    QByteArray blob(blobLength, Qt::Uninitialized);
    const auto blobOwner = qScopeGuard([&] { SecureZeroMemory(blob.data(), blob.size()); });
    if (NCryptExportKey(key, 0, LEGACY_RSAPRIVATE_BLOB, nullptr, reinterpret_cast<BYTE*>(blob.data()),
                        blobLength, &blobLength, 0) != ERROR_SUCCESS)
        throw std::runtime_error("Windows could not read the device key.");
    BYTE* encoded = nullptr;
    DWORD encodedLength = 0;
    const auto encodedOwner = qScopeGuard([&] {
        if (encoded) {
            SecureZeroMemory(encoded, encodedLength);
            LocalFree(encoded);
        }
    });
    if (!CryptEncodeObjectEx(X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, PKCS_RSA_PRIVATE_KEY,
                             blob.constData(), CRYPT_ENCODE_ALLOC_FLAG, nullptr, &encoded, &encodedLength))
        throw std::runtime_error("Windows could not encode the device key.");

    return {
        QSslCertificate(QByteArray(reinterpret_cast<const char*>(certificate->pbCertEncoded),
                                   certificate->cbCertEncoded), QSsl::Der),
        QSslKey(QByteArray(reinterpret_cast<const char*>(encoded), encodedLength), QSsl::Rsa,
                QSsl::Der, QSsl::PrivateKey)
    };
}
}

bool saveBootIdentity(QSettings& store, const Identity& identity)
{
    const auto protectedKey = cryptLocal(identity.key.toDer(), true, true);
    if (protectedKey.isEmpty()) return false;
    store.setValue("identity/certificate", identity.certificate.toDer());
    store.setValue("identity/key", protectedKey);
    store.sync();
    return store.status() == QSettings::NoError;
}

Identity loadIdentity(QSettings& store, bool requireExisting = false)
{
    if (store.contains("identity/key")) {
        auto decrypted = cryptLocal(store.value("identity/key").toByteArray(), false);
        const auto clear = qScopeGuard([&] { SecureZeroMemory(decrypted.data(), decrypted.size()); });
        Identity identity{QSslCertificate(store.value("identity/certificate").toByteArray(), QSsl::Der),
                          QSslKey(decrypted, QSsl::Rsa, QSsl::Der, QSsl::PrivateKey)};
        if (identity.certificate.isNull() || identity.key.isNull())
            throw std::runtime_error("The stored device identity could not be opened.");
        return identity;
    }

    if (requireExisting) throw std::runtime_error("开机访问未配置设备身份。");
    auto identity = generateIdentity();
    if (identity.certificate.isNull() || identity.key.isNull())
        throw std::runtime_error("Qt could not load the generated device identity.");
    const auto protectedKey = cryptLocal(identity.key.toDer(), true);
    if (protectedKey.isEmpty()) throw std::runtime_error("DPAPI could not protect the device private key.");
    store.setValue("identity/certificate", identity.certificate.toDer());
    store.setValue("identity/key", protectedKey);
    store.sync();
    if (store.status() != QSettings::NoError)
        throw std::runtime_error("The device identity could not be saved.");
    return identity;
}
}
