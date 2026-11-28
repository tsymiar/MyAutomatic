// swift-tools-version:5.9
import PackageDescription

let package = Package(
    name: "FileTransfer",
    platforms: [.macOS(.v13)],
    targets: [
        .target(
            name: "FileTransferCore",
            path: "Sources/FileTransferCore",
            sources: [
                "TransferEngine.cpp",
                "TransferBridge.cpp",
                "ChatBridge.cpp",
                "Chat/kcp/ikcp.c",
                "Chat/KcpSocket.cpp",
                "Chat/LanMessenger.cpp",
                "Chat/message/Message.cpp"
            ],
            publicHeadersPath: "include",
            cxxSettings: [
                .define("LOG_TAG", to: "\"FileTransfer\"")
            ],
            linkerSettings: [
                .linkedLibrary("c++")
            ]
        ),
        .executableTarget(
            name: "FileTransferMac",
            dependencies: ["FileTransferCore"],
            path: "Sources/FileTransferMac"
        )
    ],
    cxxLanguageStandard: .cxx17
)
