package dev.shivampingale.vcport

/**
 * Decode budget for in-app preview (#30). Pure arithmetic so JVM tests can
 * run it. Image and PDF sizes come from the file, which the volume's author
 * controls: a few bytes can declare a 100000 x 100000 picture.
 *
 * - An image above [MAX_DECLARED_PIXELS] is refused before decoding.
 * - A smaller one is subsampled (power of two) until the decoded bitmap is
 *   at most [MAX_DECODED_PIXELS], so a 48 MP photo still previews.
 * - A PDF page is rendered scaled to at most [MAX_PAGE_EDGE] px on its long
 *   side; a page whose declared size is absurd is refused.
 */
object PreviewBudget {
    /** 1 GB of ARGB if decoded whole; anything larger is not a real photo. */
    const val MAX_DECLARED_PIXELS = 256L * 1024L * 1024L
    /** 16 MP (64 MB ARGB) is the most one preview bitmap may take. */
    const val MAX_DECODED_PIXELS = 16L * 1024L * 1024L
    const val MAX_PAGE_EDGE = 2048
    /** PDF user space max is 14400 units (200 in) per side. */
    const val MAX_PAGE_POINTS = 14_400

    /** inSampleSize for BitmapFactory, or null to refuse the image. */
    fun sampleSize(width: Int, height: Int): Int? {
        if (width <= 0 || height <= 0) return null
        val pixels = width.toLong() * height.toLong()
        if (pixels > MAX_DECLARED_PIXELS) return null
        var sample = 1
        while ((width.toLong() / sample) * (height.toLong() / sample) > MAX_DECODED_PIXELS) {
            sample *= 2
        }
        return sample
    }

    /** Bitmap size for one PDF page of [width] x [height] points, or null to refuse. */
    fun pageBitmapSize(width: Int, height: Int): Pair<Int, Int>? {
        if (width <= 0 || height <= 0 || width > MAX_PAGE_POINTS || height > MAX_PAGE_POINTS) return null
        val longSide = maxOf(width, height)
        if (longSide <= MAX_PAGE_EDGE) return width to height
        val scale = MAX_PAGE_EDGE.toDouble() / longSide
        val w = (width * scale).toInt().coerceAtLeast(1)
        val h = (height * scale).toInt().coerceAtLeast(1)
        return w to h
    }
}
