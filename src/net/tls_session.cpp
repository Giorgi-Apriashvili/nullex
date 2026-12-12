#include "net/tls_session.hpp"

#include "core/crypto.hpp"

#include <windows.h>

#define SECURITY_WIN32
#define SCHANNEL_USE_BLACKLISTS
#include <subauth.h>
#include <schannel.h>
#include <security.h>
#include <wincrypt.h>

#include <algorithm>
#include <cstring>
#include <format>

namespace nullex::net {

namespace {

std::string protocol_name(DWORD proto) {
#ifdef SP_PROT_TLS1_3_CLIENT
    if (proto & SP_PROT_TLS1_3_CLIENT) return "TLS 1.3";
#endif
    if (proto & SP_PROT_TLS1_2_CLIENT) return "TLS 1.2";
    if (proto & SP_PROT_TLS1_1_CLIENT) return "TLS 1.1";
    if (proto & SP_PROT_TLS1_0_CLIENT) return "TLS 1.0";
    return "TLS";
}

std::string cipher_name(ALG_ID alg, DWORD strength) {
    switch (alg) {
    case CALG_AES_256: return "AES-256";
    case CALG_AES_128: return "AES-128";
#ifdef CALG_CHACHA20
    case CALG_CHACHA20: return "ChaCha20";
#endif
    default: return strength > 0 ? std::format("{}-bit", strength) : "AEAD";
    }
}

PCCERT_CONTEXT find_client_cert(std::string_view thumbprint_hex, HCERTSTORE& out_store) {
    out_store = nullptr;
    const std::string clean = TlsSession::normalize_fingerprint(thumbprint_hex);
    if (clean.empty() || clean.size() % 2 != 0) return nullptr;

    std::vector<BYTE> bytes(clean.size() / 2);
    auto hex_nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        const int hi = hex_nibble(clean[i * 2]);
        const int lo = hex_nibble(clean[i * 2 + 1]);
        if (hi < 0 || lo < 0) return nullptr;
        bytes[i] = static_cast<BYTE>((hi << 4) | lo);
    }

    out_store = CertOpenSystemStoreW(0, L"MY");
    if (!out_store) return nullptr;

    CRYPT_HASH_BLOB blob{};
    blob.cbData = static_cast<DWORD>(bytes.size());
    blob.pbData = bytes.data();

    const DWORD find_type = bytes.size() == 32 ? CERT_FIND_SHA256_HASH : CERT_FIND_SHA1_HASH;
    PCCERT_CONTEXT cert =
        CertFindCertificateInStore(out_store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, 0, find_type,
                                   &blob, nullptr);
    if (!cert) {
        CertCloseStore(out_store, 0);
        out_store = nullptr;
    }
    return cert;
}

} // namespace

struct TlsSession::Impl {
    TlsOptions options;
    TlsInfo info;

    CredHandle cred{};
    bool has_cred = false;
    CtxtHandle ctxt{};
    bool has_ctxt = false;
    SecPkgContext_StreamSizes sizes{};
    bool handshake_done = false;
    bool shutting_down = false;

    HCERTSTORE client_store = nullptr;
    PCCERT_CONTEXT client_cert = nullptr;

    std::vector<std::uint8_t> enc_in;
    std::vector<std::uint8_t> outgoing;
    std::vector<std::uint8_t> decrypted;

    ~Impl() {
        if (has_ctxt) DeleteSecurityContext(&ctxt);
        if (has_cred) FreeCredentialsHandle(&cred);
        if (client_cert) CertFreeCertificateContext(client_cert);
        if (client_store) CertCloseStore(client_store, 0);
    }

    core::Result<> verify_peer_cert() {
        PCCERT_CONTEXT peer = nullptr;
        const SECURITY_STATUS st = QueryContextAttributesW(&ctxt, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &peer);
        if (st != SEC_E_OK || !peer) {
            return core::fail("TLS server did not present a certificate");
        }
        struct CertGuard {
            PCCERT_CONTEXT p;
            ~CertGuard() {
                if (p) CertFreeCertificateContext(p);
            }
        } guard{peer};

        const auto digest = core::crypto::sha256(
            std::span<const std::uint8_t>(peer->pbCertEncoded, peer->cbCertEncoded));
        if (digest) info.peer_sha256 = core::crypto::to_hex(*digest);

        if (!options.pin_sha256.empty()) {
            const std::string expected = TlsSession::normalize_fingerprint(options.pin_sha256);
            if (!core::crypto::ct_equal(info.peer_sha256, expected)) {
                return core::failf("TLS certificate pin mismatch (got {})", info.peer_sha256);
            }
            info.verified = true;
            return {};
        }

        if (!options.verify_peer) {
            info.verified = false;
            return {};
        }

        CERT_CHAIN_PARA chain_para{};
        chain_para.cbSize = sizeof(chain_para);
        PCCERT_CHAIN_CONTEXT chain = nullptr;
        if (!CertGetCertificateChain(nullptr, peer, nullptr, peer->hCertStore, &chain_para, 0,
                                     nullptr, &chain) ||
            !chain) {
            return core::failf("CertGetCertificateChain failed: {}",
                               core::win32_error_message(GetLastError()));
        }
        struct ChainGuard {
            PCCERT_CHAIN_CONTEXT c;
            ~ChainGuard() {
                if (c) CertFreeCertificateChain(c);
            }
        } chain_guard{chain};

        std::wstring wserver = core::to_wide(options.server_name);
        SSL_EXTRA_CERT_CHAIN_POLICY_PARA ssl_para{};
        ssl_para.cbSize = sizeof(ssl_para);
        ssl_para.dwAuthType = AUTHTYPE_SERVER;
        ssl_para.pwszServerName = wserver.empty() ? nullptr : wserver.data();

        CERT_CHAIN_POLICY_PARA policy_para{};
        policy_para.cbSize = sizeof(policy_para);
        policy_para.pvExtraPolicyPara = &ssl_para;

        CERT_CHAIN_POLICY_STATUS policy_status{};
        policy_status.cbSize = sizeof(policy_status);

        if (!CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain, &policy_para,
                                              &policy_status)) {
            return core::failf("CertVerifyCertificateChainPolicy failed: {}",
                               core::win32_error_message(GetLastError()));
        }
        if (policy_status.dwError != 0) {
            return core::failf("TLS certificate verification failed: {}",
                               core::win32_error_message(policy_status.dwError));
        }
        info.verified = true;
        return {};
    }

    core::Result<> finalize_handshake() {
        if (auto r = verify_peer_cert(); !r) return r;
        const SECURITY_STATUS st = QueryContextAttributesW(&ctxt, SECPKG_ATTR_STREAM_SIZES, &sizes);
        if (st != SEC_E_OK) {
            return core::failf("QueryContextAttributes(STREAM_SIZES) failed: 0x{:08x}",
                               static_cast<unsigned>(st));
        }
        SecPkgContext_ConnectionInfo conn{};
        if (QueryContextAttributesW(&ctxt, SECPKG_ATTR_CONNECTION_INFO, &conn) == SEC_E_OK) {
            info.protocol = protocol_name(conn.dwProtocol);
            info.cipher_info = cipher_name(conn.aiCipher, conn.dwCipherStrength);
        } else {
            info.protocol = "TLS";
        }
        handshake_done = true;
        return {};
    }

    core::Result<> step_handshake() {
        const DWORD req_flags = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT |
                                ISC_REQ_CONFIDENTIALITY | ISC_REQ_EXTENDED_ERROR |
                                ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM |
                                ISC_REQ_MANUAL_CRED_VALIDATION;
        std::wstring target = core::to_wide(options.server_name);

        for (;;) {
            SecBuffer in_bufs[2]{};
            in_bufs[0].BufferType = SECBUFFER_TOKEN;
            in_bufs[0].pvBuffer = enc_in.empty() ? nullptr : enc_in.data();
            in_bufs[0].cbBuffer = static_cast<unsigned long>(enc_in.size());
            in_bufs[1].BufferType = SECBUFFER_EMPTY;

            SecBufferDesc in_desc{};
            in_desc.ulVersion = SECBUFFER_VERSION;
            in_desc.cBuffers = 2;
            in_desc.pBuffers = in_bufs;

            SecBuffer out_bufs[2]{};
            out_bufs[0].BufferType = SECBUFFER_TOKEN;
            out_bufs[1].BufferType = SECBUFFER_ALERT;

            SecBufferDesc out_desc{};
            out_desc.ulVersion = SECBUFFER_VERSION;
            out_desc.cBuffers = 2;
            out_desc.pBuffers = out_bufs;

            DWORD out_flags = 0;
            const SECURITY_STATUS st = InitializeSecurityContextW(
                &cred, has_ctxt ? &ctxt : nullptr, target.empty() ? nullptr : target.data(),
                req_flags, 0, 0, has_ctxt ? &in_desc : nullptr, 0, has_ctxt ? nullptr : &ctxt,
                &out_desc, &out_flags, nullptr);

            if (st == SEC_E_OK || st == SEC_I_CONTINUE_NEEDED ||
                (FAILED(st) && (out_flags & ISC_RET_EXTENDED_ERROR))) {
                if (out_bufs[0].cbBuffer > 0 && out_bufs[0].pvBuffer != nullptr) {
                    const auto* p = static_cast<const std::uint8_t*>(out_bufs[0].pvBuffer);
                    outgoing.insert(outgoing.end(), p, p + out_bufs[0].cbBuffer);
                    FreeContextBuffer(out_bufs[0].pvBuffer);
                }
                if (out_bufs[1].pvBuffer != nullptr) FreeContextBuffer(out_bufs[1].pvBuffer);
            } else {
                if (out_bufs[0].pvBuffer != nullptr) FreeContextBuffer(out_bufs[0].pvBuffer);
                if (out_bufs[1].pvBuffer != nullptr) FreeContextBuffer(out_bufs[1].pvBuffer);
            }

            if (st == SEC_E_INCOMPLETE_MESSAGE) {
                return {}; // Need more bytes from peer.
            }

            if (st == SEC_I_CONTINUE_NEEDED || st == SEC_E_OK) {
                has_ctxt = true;
                if (in_bufs[1].BufferType == SECBUFFER_EXTRA && in_bufs[1].cbBuffer > 0) {
                    const std::size_t extra = in_bufs[1].cbBuffer;
                    const std::size_t consumed = enc_in.size() - extra;
                    enc_in.erase(enc_in.begin(), enc_in.begin() + static_cast<std::ptrdiff_t>(consumed));
                } else if (has_ctxt && in_bufs[0].cbBuffer > 0) {
                    enc_in.clear();
                }

                if (st == SEC_E_OK) {
                    return finalize_handshake();
                }
                if (enc_in.empty()) return {};
                continue;
            }

            if (st == SEC_I_INCOMPLETE_CREDENTIALS) {
                return core::fail("TLS server requested a client certificate (configure CertFP)");
            }
            return core::failf("TLS handshake failed: 0x{:08x} ({})", static_cast<unsigned>(st),
                               core::win32_error_message(static_cast<std::uint32_t>(st)));
        }
    }

    core::Result<bool> decrypt_records() {
        while (!enc_in.empty()) {
            SecBuffer bufs[4]{};
            bufs[0].BufferType = SECBUFFER_DATA;
            bufs[0].pvBuffer = enc_in.data();
            bufs[0].cbBuffer = static_cast<unsigned long>(enc_in.size());
            bufs[1].BufferType = SECBUFFER_EMPTY;
            bufs[2].BufferType = SECBUFFER_EMPTY;
            bufs[3].BufferType = SECBUFFER_EMPTY;

            SecBufferDesc desc{};
            desc.ulVersion = SECBUFFER_VERSION;
            desc.cBuffers = 4;
            desc.pBuffers = bufs;

            const SECURITY_STATUS st = DecryptMessage(&ctxt, &desc, 0, nullptr);
            if (st == SEC_E_INCOMPLETE_MESSAGE) return true;
            if (st == SEC_I_CONTEXT_EXPIRED) {
                enc_in.clear();
                return false; // Peer sent TLS close_notify.
            }
            if (st != SEC_E_OK && st != SEC_I_RENEGOTIATE) {
                return core::failf("TLS decrypt failed: 0x{:08x}", static_cast<unsigned>(st));
            }

            std::size_t extra_len = 0;
            const std::uint8_t* extra_ptr = nullptr;
            for (const auto& b : bufs) {
                if (b.BufferType == SECBUFFER_DATA && b.cbBuffer > 0 && b.pvBuffer) {
                    const auto* p = static_cast<const std::uint8_t*>(b.pvBuffer);
                    decrypted.insert(decrypted.end(), p, p + b.cbBuffer);
                } else if (b.BufferType == SECBUFFER_EXTRA && b.cbBuffer > 0 && b.pvBuffer) {
                    extra_ptr = static_cast<const std::uint8_t*>(b.pvBuffer);
                    extra_len = b.cbBuffer;
                }
            }

            if (extra_ptr != nullptr && extra_len > 0) {
                std::memmove(enc_in.data(), extra_ptr, extra_len);
                enc_in.resize(extra_len);
            } else {
                enc_in.clear();
            }

            if (st == SEC_I_RENEGOTIATE) {
                handshake_done = false;
                if (auto r = step_handshake(); !r) return std::unexpected(r.error());
                if (!handshake_done) return true;
            }
        }
        return true;
    }
};

TlsSession::TlsSession(TlsOptions options) : impl_(std::make_unique<Impl>()) {
    impl_->options = std::move(options);
}

TlsSession::~TlsSession() = default;

core::Result<> TlsSession::start() {
    SCH_CREDENTIALS creds{};
    creds.dwVersion = SCH_CREDENTIALS_VERSION;
    creds.dwFlags = SCH_CRED_NO_DEFAULT_CREDS | SCH_CRED_MANUAL_CRED_VALIDATION |
                    SCH_USE_STRONG_CRYPTO | SCH_CRED_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT;

    if (!impl_->options.client_cert_thumbprint.empty()) {
        impl_->client_cert =
            find_client_cert(impl_->options.client_cert_thumbprint, impl_->client_store);
        if (!impl_->client_cert) {
            return core::fail("configured CertFP client certificate was not found in CurrentUser\\MY");
        }
        creds.cCreds = 1;
        creds.paCred = &impl_->client_cert;
    }

    const SECURITY_STATUS st = AcquireCredentialsHandleW(
        nullptr, const_cast<LPWSTR>(UNISP_NAME_W), SECPKG_CRED_OUTBOUND, nullptr, &creds, nullptr,
        nullptr, &impl_->cred, nullptr);
    if (st != SEC_E_OK) {
        return core::failf("AcquireCredentialsHandle failed: 0x{:08x}", static_cast<unsigned>(st));
    }
    impl_->has_cred = true;
    return impl_->step_handshake();
}

core::Result<bool> TlsSession::feed_encrypted(std::span<const std::uint8_t> data) {
    if (!data.empty()) {
        impl_->enc_in.insert(impl_->enc_in.end(), data.begin(), data.end());
    }
    if (!impl_->handshake_done) {
        if (auto r = impl_->step_handshake(); !r) return std::unexpected(r.error());
        if (!impl_->handshake_done) return true;
    }
    return impl_->decrypt_records();
}

core::Result<> TlsSession::encrypt(std::span<const std::uint8_t> plaintext) {
    if (!impl_->handshake_done) return core::fail("TLS handshake is not complete");
    const std::size_t max_chunk = impl_->sizes.cbMaximumMessage > 0 ? impl_->sizes.cbMaximumMessage : 16384;
    std::size_t offset = 0;
    while (offset < plaintext.size()) {
        const std::size_t chunk = std::min(max_chunk, plaintext.size() - offset);
        std::vector<std::uint8_t> frame(impl_->sizes.cbHeader + chunk + impl_->sizes.cbTrailer);
        std::memcpy(frame.data() + impl_->sizes.cbHeader, plaintext.data() + offset, chunk);

        SecBuffer bufs[4]{};
        bufs[0].BufferType = SECBUFFER_STREAM_HEADER;
        bufs[0].pvBuffer = frame.data();
        bufs[0].cbBuffer = impl_->sizes.cbHeader;
        bufs[1].BufferType = SECBUFFER_DATA;
        bufs[1].pvBuffer = frame.data() + impl_->sizes.cbHeader;
        bufs[1].cbBuffer = static_cast<unsigned long>(chunk);
        bufs[2].BufferType = SECBUFFER_STREAM_TRAILER;
        bufs[2].pvBuffer = frame.data() + impl_->sizes.cbHeader + chunk;
        bufs[2].cbBuffer = impl_->sizes.cbTrailer;
        bufs[3].BufferType = SECBUFFER_EMPTY;

        SecBufferDesc desc{};
        desc.ulVersion = SECBUFFER_VERSION;
        desc.cBuffers = 4;
        desc.pBuffers = bufs;

        const SECURITY_STATUS st = EncryptMessage(&impl_->ctxt, 0, &desc, 0);
        if (st != SEC_E_OK) {
            return core::failf("TLS encrypt failed: 0x{:08x}", static_cast<unsigned>(st));
        }
        const std::size_t total = bufs[0].cbBuffer + bufs[1].cbBuffer + bufs[2].cbBuffer;
        impl_->outgoing.insert(impl_->outgoing.end(), frame.begin(),
                               frame.begin() + static_cast<std::ptrdiff_t>(total));
        offset += chunk;
    }
    return {};
}

void TlsSession::initiate_shutdown() {
    if (!impl_->has_ctxt || impl_->shutting_down) return;
    impl_->shutting_down = true;

    DWORD type = SCHANNEL_SHUTDOWN;
    SecBuffer tok{};
    tok.BufferType = SECBUFFER_TOKEN;
    tok.pvBuffer = &type;
    tok.cbBuffer = sizeof(type);
    SecBufferDesc desc{};
    desc.ulVersion = SECBUFFER_VERSION;
    desc.cBuffers = 1;
    desc.pBuffers = &tok;
    if (ApplyControlToken(&impl_->ctxt, &desc) != SEC_E_OK) return;

    SecBuffer out_buf{};
    out_buf.BufferType = SECBUFFER_TOKEN;
    SecBufferDesc out_desc{};
    out_desc.ulVersion = SECBUFFER_VERSION;
    out_desc.cBuffers = 1;
    out_desc.pBuffers = &out_buf;

    DWORD flags = 0;
    std::wstring target = core::to_wide(impl_->options.server_name);
    const SECURITY_STATUS st = InitializeSecurityContextW(
        &impl_->cred, &impl_->ctxt, target.empty() ? nullptr : target.data(),
        ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY |
            ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM,
        0, 0, nullptr, 0, nullptr, &out_desc, &flags, nullptr);
    if ((st == SEC_E_OK || st == SEC_I_CONTEXT_EXPIRED) && out_buf.cbBuffer > 0 && out_buf.pvBuffer) {
        const auto* p = static_cast<const std::uint8_t*>(out_buf.pvBuffer);
        impl_->outgoing.insert(impl_->outgoing.end(), p, p + out_buf.cbBuffer);
    }
    if (out_buf.pvBuffer) FreeContextBuffer(out_buf.pvBuffer);
}

std::vector<std::uint8_t> TlsSession::take_outgoing() {
    std::vector<std::uint8_t> out;
    out.swap(impl_->outgoing);
    return out;
}

std::vector<std::uint8_t> TlsSession::take_decrypted() {
    std::vector<std::uint8_t> out;
    out.swap(impl_->decrypted);
    return out;
}

bool TlsSession::handshake_complete() const { return impl_->handshake_done; }

const TlsInfo& TlsSession::info() const { return impl_->info; }

std::string TlsSession::normalize_fingerprint(std::string_view fp) {
    std::string out;
    out.reserve(fp.size());
    for (char c : fp) {
        if (c == ':' || c == ' ' || c == '-') continue;
        if (c >= 'A' && c <= 'F') c = static_cast<char>(c - 'A' + 'a');
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) out.push_back(c);
    }
    return out;
}

} // namespace nullex::net
