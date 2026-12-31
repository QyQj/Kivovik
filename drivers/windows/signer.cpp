#define NOMINMAX
#include <windows.h>
#include <wincrypt.h>
#include <ncrypt.h>

import std;

namespace {
#ifdef KIVOVIK_DISPLAY
constexpr auto packageName = L"KivovikDisplay";
constexpr auto certificateName = L"CN=Kivovik Local Display ";
#else
constexpr auto packageName = L"KivovikHid";
constexpr auto certificateName = L"CN=Kivovik Local HID ";
#endif

using Bytes = std::vector<BYTE>;
using Certificate = std::unique_ptr<const CERT_CONTEXT, decltype(&CertFreeCertificateContext)>;
constexpr DWORD encoding = X509_ASN_ENCODING | PKCS_7_ASN_ENCODING;

void check(bool ok, const char* operation)
{
    if (!ok) throw std::system_error(int(GetLastError()), std::system_category(), operation);
}

void keyStatus(SECURITY_STATUS error, const char* operation)
{
    if (error != ERROR_SUCCESS) throw std::system_error(error, std::system_category(), operation);
}

std::span<const BYTE> resource(WORD id)
{
    const auto entry = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
    check(entry != nullptr, "FindResource");
    const auto data = LoadResource(nullptr, entry);
    check(data != nullptr, "LoadResource");
    return {static_cast<const BYTE*>(LockResource(data)), SizeofResource(nullptr, entry)};
}

void requireOriginal(const std::filesystem::path& file, WORD id)
{
    const auto expected = resource(id);
    std::unique_ptr<void, decltype(&CloseHandle)> handle(
        CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                    FILE_FLAG_OPEN_REPARSE_POINT, nullptr), CloseHandle);
    if (handle.get() == INVALID_HANDLE_VALUE) {
        handle.release();
        check(false, "Open driver package file");
    }
    BY_HANDLE_FILE_INFORMATION info{};
    check(GetFileInformationByHandle(handle.get(), &info), "Driver package file information");
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || info.nFileSizeHigh ||
        info.nFileSizeLow != expected.size()) throw std::runtime_error("Unexpected driver package file");
    Bytes bytes(info.nFileSizeLow);
    DWORD count{};
    check(ReadFile(handle.get(), bytes.data(), info.nFileSizeLow, &count, nullptr), "Read driver package file");
    if (count != expected.size() || !std::ranges::equal(bytes, expected))
        throw std::runtime_error("Driver package differs from build");
}

struct SigningKey {
    NCRYPT_PROV_HANDLE provider{};
    NCRYPT_KEY_HANDLE key{};

    void create()
    {
        keyStatus(NCryptOpenStorageProvider(&provider, MS_KEY_STORAGE_PROVIDER, 0), "Open CNG provider");
        // A null key name makes the key ephemeral. No named container survives a failed installer.
        keyStatus(NCryptCreatePersistedKey(provider, &key, NCRYPT_RSA_ALGORITHM, nullptr, 0, 0), "Create ephemeral key");
        const auto set = [&](LPCWSTR property, DWORD value) {
            keyStatus(NCryptSetProperty(key, property, reinterpret_cast<PBYTE>(&value), sizeof(value), 0),
                      "Set signing key property");
        };
        set(NCRYPT_LENGTH_PROPERTY, 2048);
        set(NCRYPT_KEY_USAGE_PROPERTY, NCRYPT_ALLOW_SIGNING_FLAG);
        set(NCRYPT_EXPORT_POLICY_PROPERTY, 0);
        keyStatus(NCryptFinalizeKey(key, NCRYPT_SILENT_FLAG), "Finalize signing key");
    }

    void destroy()
    {
        keyStatus(NCryptFreeObject(key), "Destroy signing key");
        key = 0;
        keyStatus(NCryptFreeObject(provider), "Release CNG provider");
        provider = 0;
    }

    ~SigningKey()
    {
        if (key) NCryptFreeObject(key);
        if (provider) NCryptFreeObject(provider);
    }
};

Bytes encode(LPCSTR type, const void* value)
{
    DWORD length{};
    check(CryptEncodeObject(X509_ASN_ENCODING, type, value, nullptr, &length), "Measure certificate extension");
    Bytes bytes(length);
    check(CryptEncodeObject(X509_ASN_ENCODING, type, value, bytes.data(), &length), "Encode certificate extension");
    return bytes;
}

Certificate createCertificate(NCRYPT_KEY_HANDLE key)
{
    GUID guid{};
    if (CoCreateGuid(&guid) != S_OK) throw std::runtime_error("Generate signing identity");
    std::wstring subject = certificateName;
    for (const auto b : std::as_bytes(std::span(&guid, 1)))
        subject += std::format(L"{:02x}", std::to_integer<unsigned>(b));
    BYTE name[256]{};
    CERT_NAME_BLOB blob{sizeof(name), name};
    check(CertStrToNameW(X509_ASN_ENCODING, subject.c_str(), CERT_X500_NAME_STR, nullptr, name,
                         &blob.cbData, nullptr), "Encode signing identity");

    char codeSigning[] = szOID_PKIX_KP_CODE_SIGNING;
    LPSTR purposes[]{codeSigning};
    CERT_ENHKEY_USAGE eku{1, purposes};
    BYTE usage = CERT_DIGITAL_SIGNATURE_KEY_USAGE;
    CRYPT_BIT_BLOB keyUsage{1, &usage, 7};
    CERT_BASIC_CONSTRAINTS2_INFO constraints{};
    auto purpose = encode(X509_ENHANCED_KEY_USAGE, &eku);
    auto digital = encode(X509_KEY_USAGE, &keyUsage);
    auto basic = encode(X509_BASIC_CONSTRAINTS2, &constraints);
    CERT_EXTENSION fields[]{
        {const_cast<char*>(szOID_ENHANCED_KEY_USAGE), FALSE, {DWORD(purpose.size()), purpose.data()}},
        {const_cast<char*>(szOID_KEY_USAGE), TRUE, {DWORD(digital.size()), digital.data()}},
        {const_cast<char*>(szOID_BASIC_CONSTRAINTS2), TRUE, {DWORD(basic.size()), basic.data()}}
    };
    CERT_EXTENSIONS extensions{DWORD(std::size(fields)), fields};
    CRYPT_ALGORITHM_IDENTIFIER algorithm{const_cast<char*>(szOID_RSA_SHA256RSA), {}};
    SYSTEMTIME expires{};
    GetSystemTime(&expires);
    expires.wYear += 10;
    if (expires.wMonth == 2 && expires.wDay == 29) expires.wDay = 28;
    Certificate cert(CertCreateSelfSignCertificate(key, &blob, CERT_CREATE_SELFSIGN_NO_KEY_INFO, nullptr,
                                                   &algorithm, nullptr, &expires, &extensions), CertFreeCertificateContext);
    check(bool(cert), "Create local driver certificate");
    return cert;
}

Certificate signCatalog(HCRYPTMSG message)
{
    SigningKey key;
    key.create();
    auto cert = createCertificate(key.key);
    CMSG_SIGNER_ENCODE_INFO signer{};
    signer.cbSize = sizeof(signer);
    signer.pCertInfo = cert->pCertInfo;
    signer.hNCryptKey = key.key;
    signer.HashAlgorithm.pszObjId = const_cast<char*>(szOID_NIST_sha256);
    check(CryptMsgControl(message, 0, CMSG_CTRL_ADD_SIGNER, &signer), "Sign driver catalog");
    key.destroy();
    return cert;
}

std::string base64(const BYTE* bytes, DWORD count)
{
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    DWORD length{};
    check(CryptBinaryToStringA(bytes, count, flags, nullptr, &length), "Measure base64");
    std::string value(length, '\0');
    check(CryptBinaryToStringA(bytes, count, flags, value.data(), &length), "Encode base64");
    value.resize(length);
    return value;
}
}

int wmain(int argc, wchar_t**)
try {
    if (argc != 1) throw std::runtime_error("Driver signing tool takes no arguments");
    wchar_t path[32768];
    const auto length = GetModuleFileNameW(nullptr, path, DWORD(std::size(path)));
    check(length && length < std::size(path), "Locate driver package");
    const auto folder = std::filesystem::path(path).parent_path();
    requireOriginal(folder / (std::wstring(packageName) + L".inf"), 1);
    requireOriginal(folder / (std::wstring(packageName) + L".dll"), 2);

    const auto catalog = resource(3);
    std::unique_ptr<void, decltype(&CryptMsgClose)> message(
        CryptMsgOpenToDecode(encoding, 0, 0, 0, nullptr, nullptr), CryptMsgClose);
    check(bool(message), "Open driver catalog");
    check(CryptMsgUpdate(message.get(), catalog.data(), DWORD(catalog.size()), TRUE), "Decode driver catalog");
    const auto cert = signCatalog(message.get());
    CERT_BLOB der{cert->cbCertEncoded, cert->pbCertEncoded};
    check(CryptMsgControl(message.get(), 0, CMSG_CTRL_ADD_CERT, &der), "Attach public certificate");
    DWORD size{};
    check(CryptMsgGetParam(message.get(), CMSG_ENCODED_MESSAGE, 0, nullptr, &size), "Measure signed catalog");
    Bytes data(size);
    check(CryptMsgGetParam(message.get(), CMSG_ENCODED_MESSAGE, 0, data.data(), &size), "Encode signed catalog");
    const auto output = base64(der.pbData, der.cbData) + "\n" + base64(data.data(), size) + "\n";
    std::cout << output << std::flush;
    return std::cout ? 0 : 1;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
