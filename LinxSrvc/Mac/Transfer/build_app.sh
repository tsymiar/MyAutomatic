#!/bin/bash
set -e

# ── Build script for the Transfer project ────────────────────────────
#   ./build_app.sh          # auto: macOS -> FileTransfer.app, Linux -> transfer
#   ./build_app.sh app      # force macOS app build (needs macOS + Swift)
#   ./build_app.sh test     # force transfer build (macOS/Linux, C++ core only)
#   ./build_app.sh clean    # remove build outputs (.build, FileTransferMac.app)
#   CODESIGN_IDENTITY="..." ./build_app.sh app  # use a specific signing cert

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
CORE_DIR="${SCRIPT_DIR}/Sources/FileTransferCore"
TEST_SRC="${SCRIPT_DIR}/test/main.cpp"
TEST_OUT_DIR="${SCRIPT_DIR}/.build/test"

# Create the default self-signed code signing cert on demand so a fixed
# identity is available without manual Keychain Access steps.
ensure_sign_identity() {
    local identity="$1"
    if security find-identity -v -p codesigning | grep -Fq "\"${identity}\""; then
        return 0
    fi
    if [ -n "${CODESIGN_IDENTITY:-}" ]; then
        echo "ERROR: codesigning identity not found: ${identity}" >&2
        exit 1
    fi
    # System LibreSSL writes legacy PKCS#12 that security import accepts;
    # Homebrew OpenSSL 3 defaults to modern MAC/ciphers that Keychain rejects.
    local openssl_bin="/usr/bin/openssl"
    [ -x "${openssl_bin}" ] || openssl_bin="openssl"
    if ! command -v "${openssl_bin}" >/dev/null 2>&1; then
        echo "ERROR: openssl not found, cannot create '${identity}'" >&2
        exit 1
    fi

    echo "==> Creating code signing cert '${identity}' ..."
    local tmp
    tmp=$(mktemp -d)
    trap 'rm -rf "${tmp}"' EXIT
    cat > "${tmp}/openssl.cnf" <<EOF
[req]
distinguished_name = dn
x509_extensions = v3_code_signing
prompt = no
[dn]
CN = ${identity}
[v3_code_signing]
keyUsage = critical, digitalSignature
extendedKeyUsage = codeSigning
basicConstraints = critical, CA:FALSE
EOF
    "${openssl_bin}" req -x509 -newkey rsa:2048 -nodes \
        -keyout "${tmp}/key.pem" -out "${tmp}/cert.pem" \
        -days 3650 -config "${tmp}/openssl.cnf"
    local p12_pass
    p12_pass=$("${openssl_bin}" rand -hex 16)
    "${openssl_bin}" pkcs12 -export \
        -inkey "${tmp}/key.pem" -in "${tmp}/cert.pem" \
        -name "${identity}" \
        -out "${tmp}/cert.p12" -passout "pass:${p12_pass}"

    local keychain="${HOME}/Library/Keychains/login.keychain-db"
    if security find-certificate -c "${identity}" -k "${keychain}" >/dev/null 2>&1; then
        echo "==> Removing incomplete certificate '${identity}' ..."
        security delete-certificate -c "${identity}" "${keychain}" \
            || echo "    WARNING: could not remove incomplete cert" >&2
    fi
    security import "${tmp}/cert.p12" -k "${keychain}" -P "${p12_pass}" \
        -T /usr/bin/codesign -T /usr/bin/security
    security add-trusted-cert -r trustRoot -k "${keychain}" "${tmp}/cert.pem" \
        || echo "    WARNING: could not set cert trust; signing continues"

    if ! security find-identity -v -p codesigning | grep -Fq "\"${identity}\""; then
        echo "ERROR: created '${identity}' but codesign cannot see it" >&2
        exit 1
    fi
}

# ── macOS app: FileTransfer.app from Swift Package Manager ──────────
build_app() {
    if [ "$(uname -s)" != "Darwin" ]; then
        echo "ERROR: 'app' target requires macOS (Swift + AppKit)"
        exit 1
    fi

    local APP_NAME="FileTransferMac"
    local APP_BUNDLE="${APP_NAME}.app"
    local BUILD_DIR="${SCRIPT_DIR}/.build"

    echo "==> Building ${APP_NAME} ..."
    cd "${SCRIPT_DIR}"
    swift build -c release --disable-sandbox

    # Locate the release binary
    local BINARY
    BINARY=$(find "${BUILD_DIR}" -name "${APP_NAME}" -path "*/release/*" -type f ! -path "*.dSYM*" | head -1)
    if [ -z "${BINARY}" ]; then
        echo "ERROR: release binary not found"
        exit 1
    fi
    echo "    Binary: ${BINARY}"

    # Create .app bundle structure
    echo "==> Creating ${APP_BUNDLE} ..."
    rm -rf "${SCRIPT_DIR}/${APP_BUNDLE}"
    mkdir -p "${SCRIPT_DIR}/${APP_BUNDLE}/Contents/MacOS"
    mkdir -p "${SCRIPT_DIR}/${APP_BUNDLE}/Contents/Resources"

    cp "${BINARY}" "${SCRIPT_DIR}/${APP_BUNDLE}/Contents/MacOS/${APP_NAME}"
    cp "${SCRIPT_DIR}/Resources/AppIcon.icns" \
        "${SCRIPT_DIR}/${APP_BUNDLE}/Contents/Resources/AppIcon.icns"

    # Generate Info.plist
    cat > "${SCRIPT_DIR}/${APP_BUNDLE}/Contents/Info.plist" << 'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>en</string>
    <key>CFBundleExecutable</key>
    <string>FileTransferMac</string>
    <key>CFBundleIdentifier</key>
    <string>com.myautomatic.filetransfer</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleName</key>
    <string>FileTransfer</string>
    <key>CFBundleDisplayName</key>
    <string>FileTransfer</string>
    <key>CFBundleIconFile</key>
    <string>AppIcon.icns</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleShortVersionString</key>
    <string>1.0</string>
    <key>CFBundleVersion</key>
    <string>1</string>
    <key>LSMinimumSystemVersion</key>
    <string>13.0</string>
    <key>NSHighResolutionCapable</key>
    <true/>
    <key>NSLocalNetworkUsageDescription</key>
    <string>FileTransfer needs access to the local network to send and receive files with other devices on your LAN.</string>
    <key>NSMicrophoneUsageDescription</key>
    <string>FileTransfer uses the microphone to dictate chat messages you choose to send.</string>
    <key>NSSpeechRecognitionUsageDescription</key>
    <string>FileTransfer converts your speech to text for chat messages.</string>
</dict>
</plist>
PLIST

    # ── Sign with a fixed identity ──────────────────────────────
    # Local Network privacy tracks the app by code signing identity and
    # executable UUID; a fixed identity keeps one permission entry across
    # rebuilds. Set CODESIGN_IDENTITY to a Developer ID certificate.
    local identity="${CODESIGN_IDENTITY:-FileTransferMac Local}"
    if ! command -v codesign >/dev/null 2>&1; then
        echo "ERROR: codesign not found" >&2
        exit 1
    fi
    ensure_sign_identity "${identity}"
    echo "==> Signing ${APP_BUNDLE} with '${identity}' ..."
    codesign --force --deep --sign "${identity}" "${SCRIPT_DIR}/${APP_BUNDLE}"

    echo "==> Done: ${SCRIPT_DIR}/${APP_BUNDLE}"
    du -sh "${SCRIPT_DIR}/${APP_BUNDLE}"
}

# ── transfer: command-line server, reuses the C++ core ───────
build_test() {
    echo "==> Building transfer ..."
    mkdir -p "${TEST_OUT_DIR}"

    local CXX_BIN="${CXX:-c++}"
    local LD=()
    # Linux needs -lpthread; the engine is POSIX C++ and compiles on both
    if [ "$(uname -s)" != "Darwin" ]; then
        LD+=(-lpthread)
    fi

    "$CXX_BIN" -std=c++17 -O2 -Wall \
        -I "${CORE_DIR}" -I "${CORE_DIR}/include" \
        -DLOG_TAG='"TransferTest"' \
        "${TEST_SRC}" \
        "${CORE_DIR}/TransferEngine.cpp" \
        "${CORE_DIR}/TransferBridge.cpp" \
        -o "${TEST_OUT_DIR}/transfer" \
        "${LD[@]+"${LD[@]}"}"

    echo "==> Done: ${TEST_OUT_DIR}/transfer"
}

clean_all() {
    echo "==> Cleaning Transfer build outputs ..."
    rm -rf "${SCRIPT_DIR}/.build" "${SCRIPT_DIR}/FileTransferMac.app"
}

TARGET="${1:-auto}"
case "${TARGET}" in
    app)    build_app ;;
    test)   build_test ;;
    clean)  clean_all ;;
    auto)
        if [ "$(uname -s)" = "Darwin" ]; then
            build_app
        else
            build_test
        fi
        ;;
    *)
        echo "Usage: $0 [app|test|clean]"
        exit 1
        ;;
esac
