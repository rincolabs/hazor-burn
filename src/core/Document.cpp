#include "Document.hpp"

#include <algorithm>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

cv::Mat Document::selectionMaskForLayer(int lw, int lh,
                                         const QTransform& layerTransform) const
{
    if (lw <= 0 || lh <= 0) return {};
    // No buffer means nothing is selected, and callers read an empty Mat as
    // "no selection constraint" — the same answer the old all-zero plane gave,
    // without wrapping a null pointer in a sized cv::Mat below.
    if (!selection.hasBuffer()) return {};
    double dw = static_cast<double>(size.width());
    double dh = static_cast<double>(size.height());

    double a00 = dw * layerTransform.m11() / lw;
    double a01 = -dw * layerTransform.m21() / lh;
    double a02 = dw * 0.5 * (1.0 - layerTransform.m11() + layerTransform.m21() + layerTransform.m31());
    double a10 = -dh * layerTransform.m12() / lw;
    double a11 = dh * layerTransform.m22() / lh;
    double a12 = dh * 0.5 * (1.0 + layerTransform.m12() - layerTransform.m22() - layerTransform.m32());

    cv::Mat fullXf = (cv::Mat_<double>(2,3) << a00, a01, a02, a10, a11, a12);

    cv::Mat docMask(dh, dw, CV_8UC1,
                    const_cast<uchar*>(selection.constBits()),
                    static_cast<size_t>(selection.image().bytesPerLine()));

    cv::Mat layerMask;
    // INTER_LINEAR: the mask carries coverage values (feather/anti-alias);
    // nearest-neighbour warping turns soft edges into staircases.
    cv::warpAffine(docMask, layerMask, fullXf, cv::Size(lw, lh),
                   cv::INTER_LINEAR | cv::WARP_INVERSE_MAP,
                   cv::BORDER_CONSTANT, cv::Scalar(0));
    return layerMask;
}
