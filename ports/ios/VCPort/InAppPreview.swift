import AVKit
import ImageIO
import PDFKit
import SwiftUI
import UIKit

/// In-app preview kinds. The decrypted temp is wiped on close, dismount, and panic.
enum InAppPreviewKind {
    case image, text, pdf, audio, video, unsupported
}

struct InAppPreviewItem: Identifiable {
    let id = UUID()
    let url: URL
    let name: String
}

enum InAppPreview {
    static let maxBytes: UInt64 = 64 * 1024 * 1024
    static let textChars = 256 * 1024

    static func kind(of name: String) -> InAppPreviewKind {
        let ext = (name as NSString).pathExtension.lowercased()
        switch ext {
        case "jpg", "jpeg", "png", "gif", "webp", "bmp", "heic", "heif":
            return .image
        case "txt", "md", "json", "xml", "csv", "log", "html", "htm",
             "c", "h", "cc", "cpp", "py", "kt", "swift", "sh", "ini", "cfg":
            return .text
        case "pdf":
            return .pdf
        case "mp3", "m4a", "aac", "wav", "ogg", "flac", "oga":
            return .audio
        case "mp4", "mkv", "webm", "3gp", "mov", "m4v":
            return .video
        default:
            return .unsupported
        }
    }

    static func directory() -> URL {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("preview", isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }

    static func wipe() {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("preview", isDirectory: true)
        if let files = try? FileManager.default.contentsOfDirectory(at: dir, includingPropertiesForKeys: nil) {
            for url in files {
                wipeFile(url)
            }
        }
        try? FileManager.default.removeItem(at: dir)
    }

    /// Native VC_ERR_TOO_LARGE: over maxBytes, nothing was written.
    static let rcTooLarge: Int32 = -13

    static func materialize(handle: OpaquePointer, volumePath: String, name: String) -> URL? {
        materializeResult(handle: handle, volumePath: volumePath, name: name).url
    }

    /// Export one file for preview. The size cap is checked by the native layer
    /// before the temp exists (#29), so a file over the cap never reaches the
    /// disk as plaintext. Any failure wipes (overwrite, then delete) whatever
    /// part was written; it used to be a plain remove.
    static func materializeResult(handle: OpaquePointer, volumePath: String, name: String) -> (url: URL?, rc: Int32) {
        wipe()
        let dest = directory().appendingPathComponent(safeName(name))
        let rc = VcMobileBridge.exportFileMax(handle, name: volumePath, dest: dest.path, maxBytes: maxBytes)
        let size = (try? FileManager.default.attributesOfItem(atPath: dest.path)[.size] as? NSNumber)?.uint64Value ?? 0
        if rc != 0 || size == 0 || size > maxBytes {
            wipeFile(dest)
            return (nil, rc != 0 ? rc : -1)
        }
        return (dest, 0)
    }

    static func readText(_ url: URL) -> String {
        let raw = (try? String(contentsOf: url, encoding: .utf8)) ?? ""
        if raw.count > textChars {
            return String(raw.prefix(textChars)) + "\n… truncated …"
        }
        return raw
    }

    static func hexHead(_ url: URL, n: Int = 256) -> String {
        guard let data = try? Data(contentsOf: url) else { return "" }
        return data.prefix(n).map { String(format: "%02x", $0) }.joined(separator: " ")
    }

    static func safeName(_ name: String) -> String {
        let base = (name as NSString).lastPathComponent
        let trimmed = base.replacingOccurrences(of: "/", with: "_")
        // #35: "." and ".." would name the preview folder or its parent.
        return trimmed.isEmpty || trimmed == "." || trimmed == ".." ? "file" : trimmed
    }

    private static func wipeFile(_ url: URL) {
        PlainWipe.wipe(url)
    }

    /// Bounds first, then a thumbnail no larger than the budget (#30).
    /// A plain UIImage from the file decoded at whatever size the file declared.
    static func decodeImage(_ url: URL) -> UIImage? {
        guard let src = CGImageSourceCreateWithURL(url as CFURL, [kCGImageSourceShouldCache: false] as CFDictionary),
              let props = CGImageSourceCopyPropertiesAtIndex(src, 0, nil) as? [CFString: Any],
              let w = (props[kCGImagePropertyPixelWidth] as? NSNumber)?.intValue,
              let h = (props[kCGImagePropertyPixelHeight] as? NSNumber)?.intValue,
              let edge = PreviewBudget.maxEdge(width: w, height: h) else { return nil }
        let opts: [CFString: Any] = [
            kCGImageSourceCreateThumbnailFromImageAlways: true,
            kCGImageSourceCreateThumbnailWithTransform: true,
            kCGImageSourceShouldCacheImmediately: true,
            kCGImageSourceThumbnailMaxPixelSize: edge
        ]
        guard let cg = CGImageSourceCreateThumbnailAtIndex(src, 0, opts as CFDictionary) else { return nil }
        return UIImage(cgImage: cg)
    }
}

/// Decode budget for in-app preview (#30). Kotlin twin: PreviewBudget.kt.
/// Image and PDF sizes come from the file, which the volume's author controls.
enum PreviewBudget {
    /// Larger than any real photo: refused before decoding.
    static let maxDeclaredPixels: Int64 = 256 * 1024 * 1024
    /// Most pixels one preview bitmap may take (16 MP, 64 MB RGBA).
    static let maxDecodedPixels: Int64 = 16 * 1024 * 1024
    /// PDF user space max is 14400 units (200 in) per side.
    static let maxPagePoints: CGFloat = 14_400
    static let maxPages = 8

    /// Longest edge to decode at, or nil to refuse the image.
    static func maxEdge(width: Int, height: Int) -> Int? {
        guard width > 0, height > 0 else { return nil }
        let pixels = Int64(width) * Int64(height)
        if pixels > maxDeclaredPixels { return nil }
        let longSide = max(width, height)
        if pixels <= maxDecodedPixels { return longSide }
        let scale = (Double(maxDecodedPixels) / Double(pixels)).squareRoot()
        return max(1, Int(Double(longSide) * scale))
    }

    static func pageOK(_ bounds: CGRect) -> Bool {
        bounds.width > 0 && bounds.height > 0 && bounds.width <= maxPagePoints && bounds.height <= maxPagePoints
    }
}

struct InAppPreviewSheet: View {
    let item: InAppPreviewItem
    let onClose: () -> Void
    /// Pasteboard state when the preview opened (#65): anything copied while
    /// it is in front is cleared when it goes away.
    @State private var pasteCount = UIPasteboard.general.changeCount

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 12) {
                    Text("Inside VC Port. Not VLC, Files, or another app.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    content
                }
                .padding()
                .frame(maxWidth: .infinity, alignment: .leading)
            }
            .navigationTitle(item.name)
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button("Close") { onClose() }
                        .portTag("in_app_preview_close")
                }
            }
        }
        .portTag("in_app_preview")
        .onDisappear { SensitivePaste.clearIfChanged(since: pasteCount) }
    }

    @ViewBuilder
    private var content: some View {
        switch InAppPreview.kind(of: item.name) {
        case .image:
            if let ui = InAppPreview.decodeImage(item.url) {
                Image(uiImage: ui)
                    .resizable()
                    .scaledToFit()
            } else {
                Text("Could not show this image in-app (damaged, or larger than the preview allows).")
            }
        case .text:
            // #65: no text selection, so nothing in the preview can be copied
            // to the general pasteboard.
            Text(InAppPreview.readText(item.url))
                .font(.system(.footnote, design: .monospaced))
                .textSelection(.disabled)
                .portTag("in_app_preview_text")
        case .pdf:
            if let doc = SafePdf.document(item.url) {
                PdfPreviewView(document: doc)
                    .frame(minHeight: 360)
            } else {
                Text("Could not show this PDF in-app (damaged, or a page larger than the preview allows).")
            }
        case .audio, .video:
            VideoPlayer(player: AVPlayer(url: item.url))
                .frame(minHeight: 180)
        case .unsupported:
            Text("This type is not decoded in-app (Office and unknown binaries stay in the volume). Copy to device if you need another tool — that leaves plaintext on the phone.")
                .font(.caption)
            Text(InAppPreview.hexHead(item.url))
                .font(.system(.footnote, design: .monospaced))
        }
    }
}

/// PDF preview that stays inside VC Port (#31) and cannot copy (#65).
enum SafePdf {
    /// The document with every action that leaves the app removed: URL and
    /// launch actions, links to other files, and widget/link annotations that
    /// carry them. Pages larger than the budget refuse the whole file (#30).
    static func document(_ url: URL) -> PDFDocument? {
        guard let doc = PDFDocument(url: url), doc.pageCount > 0 else { return nil }
        while doc.pageCount > PreviewBudget.maxPages {
            doc.removePage(at: doc.pageCount - 1)
        }
        for i in 0..<doc.pageCount {
            guard let page = doc.page(at: i) else { return nil }
            if !PreviewBudget.pageOK(page.bounds(for: .mediaBox)) { return nil }
            for annotation in page.annotations where leavesApp(annotation) {
                page.removeAnnotation(annotation)
            }
        }
        return doc
    }

    static func leavesApp(_ annotation: PDFAnnotation) -> Bool {
        if annotation.url != nil { return true }
        if let action = annotation.action, !(action is PDFActionGoTo) { return true }
        return false
    }
}

/// PDFView without copy, share, lookup, or text selection (#65).
final class NoCopyPDFView: PDFView {
    override func canPerformAction(_ action: Selector, withSender sender: Any?) -> Bool {
        false
    }

    override func addGestureRecognizer(_ gestureRecognizer: UIGestureRecognizer) {
        // Long press starts text selection and the edit menu.
        if gestureRecognizer is UILongPressGestureRecognizer {
            gestureRecognizer.isEnabled = false
        }
        super.addGestureRecognizer(gestureRecognizer)
    }
}

private struct PdfPreviewView: UIViewRepresentable {
    let document: PDFDocument

    final class Coordinator: NSObject, PDFViewDelegate {
        /// #31: a link tap never opens Safari or another app. In-document
        /// GoTo links still move between pages inside the preview.
        func pdfViewWillClick(onLink sender: PDFView, with url: URL) {}
        func pdfViewOpenPDF(_ sender: PDFView, forRemoteGoToAction action: PDFActionRemoteGoTo) {}
    }

    func makeCoordinator() -> Coordinator { Coordinator() }

    func makeUIView(context: Context) -> PDFView {
        let view = NoCopyPDFView()
        view.autoScales = true
        view.delegate = context.coordinator
        view.document = document
        if #available(iOS 16.0, *) {
            view.isFindInteractionEnabled = false
        }
        return view
    }

    func updateUIView(_ uiView: PDFView, context: Context) {}
}
