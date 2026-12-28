#include "vision/eye_tracker.hpp"

#include "vision/embedded_models.hpp"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <fstream>
#include <net.h>
#include <vector>

namespace camfx {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr int kBlazeTargetSize = 320;
constexpr int kLandmarkInputSize = 192;
constexpr float kBlazeProbThresh = 0.52f;
constexpr float kBlazeNmsThresh = 0.30f;

struct Point2f {
    float x = 0.0f;
    float y = 0.0f;
};

struct Point3f {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct FaceBox {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    float score = 0.0f;
    std::array<Point2f, 5> pts{};
};

struct Affine2x3 {
    // dst_x = m[0]*src_x + m[1]*src_y + m[2]
    // dst_y = m[3]*src_x + m[4]*src_y + m[5]
    float m[6] = {1, 0, 0, 0, 1, 0};
};

// MediaPipe FaceMesh attention contour indices (first 16 points form the exact eye contour:
// 0 = outer corner, 8 = inner corner, 3/4/5 = lower eyelid, 11/12/13 = upper eyelid).
// Note anatomical naming: MediaPipe's "left_eye_idxs" (33..133) is the subject's RIGHT eye
// (appears on viewer's left in an unmirrored photo); "right_eye_idxs" (263..362) is the
// subject's LEFT eye (appears on viewer's right in an unmirrored photo).
const std::vector<int> kSubjectRightEyeIdxs = {
    33, 7, 163, 144, 145, 153, 154, 155, 133, 246, 161, 160, 159, 158, 157, 173,
    130, 25, 110, 24, 23, 22, 26, 112, 243, 247, 30, 29, 27, 28, 56, 190,
    226, 31, 228, 229, 230, 231, 232, 233, 244, 113, 225, 224, 223, 222, 221, 189,
    35, 124, 46, 53, 52, 65, 143, 111, 117, 118, 119, 120, 121, 128, 245, 156,
    70, 63, 105, 66, 107, 55, 193,
};

const std::vector<int> kSubjectLeftEyeIdxs = {
    263, 249, 390, 373, 374, 380, 381, 382, 362, 466, 388, 387, 386, 385, 384, 398,
    359, 255, 339, 254, 253, 252, 256, 341, 463, 467, 260, 259, 257, 258, 286, 414,
    446, 261, 448, 449, 450, 451, 452, 453, 464, 342, 445, 444, 443, 442, 441, 413,
    265, 353, 276, 283, 282, 295, 372, 340, 346, 347, 348, 349, 350, 357, 465, 383,
    300, 293, 334, 296, 336, 285, 417,
};

constexpr float kTransMatrixScale[16] = {
    1.0f, 1.0f, 4.0f, 4.0f,
    1.0f, 1.0f, 4.0f, 4.0f,
    0.25f, 0.25f, 1.0f, 1.0f,
    0.25f, 0.25f, 1.0f, 1.0f,
};

inline float sigmoidf(float x) {
    return 1.0f / (1.0f + std::exp(-x));
}

inline float dist2d(Point2f a, Point2f b) {
    return std::hypot(a.x - b.x, a.y - b.y);
}

inline float normalize_radians(float angle) {
    return angle - 2.0f * kPi * std::floor((angle + kPi) / (2.0f * kPi));
}

inline float iou(const FaceBox& a, const FaceBox& b) {
    const float ix0 = std::max(a.x, b.x);
    const float iy0 = std::max(a.y, b.y);
    const float ix1 = std::min(a.x + a.w, b.x + b.w);
    const float iy1 = std::min(a.y + a.h, b.y + b.h);
    const float iw = std::max(0.0f, ix1 - ix0);
    const float ih = std::max(0.0f, iy1 - iy0);
    const float inter = iw * ih;
    const float uni = a.w * a.h + b.w * b.h - inter;
    return (uni > 1e-6f) ? (inter / uni) : 0.0f;
}

inline bool is_finite_pt(Point2f p) {
    return std::isfinite(p.x) && std::isfinite(p.y);
}

void generate_proposals(const float anchors[6], int stride, int in_w, int in_h,
                        const ncnn::Mat& feat_blob, float prob_threshold,
                        std::vector<FaceBox>& proposals) {
    if (feat_blob.empty() || feat_blob.data == nullptr ||
        feat_blob.elemsize != sizeof(float) ||
        feat_blob.c < 3 || feat_blob.w < 15 || feat_blob.h <= 0 ||
        stride <= 0 || in_w <= 0 || in_h <= 0) {
        return;
    }

    const int num_grid = feat_blob.h;
    int num_grid_x = 1;
    int num_grid_y = 1;
    if (in_w > in_h) {
        num_grid_x = std::max(1, in_w / stride);
        num_grid_y = std::max(1, num_grid / num_grid_x);
    } else {
        num_grid_y = std::max(1, in_h / stride);
        num_grid_x = std::max(1, num_grid / num_grid_y);
    }

    for (int q = 0; q < 3; ++q) {
        const float anchor_w = anchors[q * 2];
        const float anchor_h = anchors[q * 2 + 1];
        const ncnn::Mat feat = feat_blob.channel(q);
        if (feat.empty() || feat.data == nullptr || feat.w < 15 || feat.h <= 0) continue;

        for (int i = 0; i < num_grid_y; ++i) {
            for (int j = 0; j < num_grid_x; ++j) {
                const int row_idx = i * num_grid_x + j;
                if (row_idx >= feat.h) continue;
                const float* featptr = feat.row(row_idx);
                if (!std::isfinite(featptr[4])) continue;
                const float conf = sigmoidf(featptr[4]);
                if (!std::isfinite(conf) || !(conf >= prob_threshold)) continue;

                bool all_finite = true;
                for (int k = 0; k < 15; ++k) {
                    if (!std::isfinite(featptr[k])) {
                        all_finite = false;
                        break;
                    }
                }
                if (!all_finite) continue;

                const float dx = sigmoidf(featptr[0]);
                const float dy = sigmoidf(featptr[1]);
                const float dw = sigmoidf(featptr[2]);
                const float dh = sigmoidf(featptr[3]);

                const float pb_cx = (dx * 2.0f - 0.5f + static_cast<float>(j)) * static_cast<float>(stride);
                const float pb_cy = (dy * 2.0f - 0.5f + static_cast<float>(i)) * static_cast<float>(stride);
                const float pb_w = (dw * 2.0f) * (dw * 2.0f) * anchor_w;
                const float pb_h = (dh * 2.0f) * (dh * 2.0f) * anchor_h;

                FaceBox obj;
                obj.x = pb_cx - pb_w * 0.5f;
                obj.y = pb_cy - pb_h * 0.5f;
                obj.w = pb_w;
                obj.h = pb_h;
                obj.score = conf;
                if (!std::isfinite(obj.x) || !std::isfinite(obj.y) ||
                    !std::isfinite(obj.w) || !std::isfinite(obj.h) ||
                    !(obj.w > 0.0f && obj.h > 0.0f)) {
                    continue;
                }
                bool pts_ok = true;
                for (int l = 0; l < 5; ++l) {
                    obj.pts[static_cast<size_t>(l)] = {
                        featptr[2 * l + 5] * anchor_w + static_cast<float>(j * stride),
                        featptr[2 * l + 6] * anchor_h + static_cast<float>(i * stride),
                    };
                    if (!is_finite_pt(obj.pts[static_cast<size_t>(l)])) {
                        pts_ok = false;
                        break;
                    }
                }
                if (!pts_ok) continue;
                proposals.push_back(obj);
            }
        }
    }
}

// Compute affine transform mapping rotated ROI centered at (cx, cy) of side `roi_size`
// with clockwise roll `rot_rad` into [0, dst_size] x [0, dst_size], plus its inverse
// (dst -> src) used both for bilinear cropping and projecting landmarks back to image space.
void make_roi_affine(float cx, float cy, float roi_size, float rot_rad, int dst_size,
                     Affine2x3& dst_to_src) {
    const float s = roi_size / static_cast<float>(dst_size);
    const float c = std::cos(rot_rad) * s;
    const float sn = std::sin(rot_rad) * s;
    const float half = static_cast<float>(dst_size) * 0.5f;
    // src = center + R(rot) * ((dst - half) * s)
    dst_to_src.m[0] = c;
    dst_to_src.m[1] = -sn;
    dst_to_src.m[2] = cx - c * half + sn * half;
    dst_to_src.m[3] = sn;
    dst_to_src.m[4] = c;
    dst_to_src.m[5] = cy - sn * half - c * half;
}

void warp_rgb_bilinear(const uint8_t* src, int src_w, int src_h,
                       const Affine2x3& dst_to_src,
                       uint8_t* dst, int dst_w, int dst_h) {
    if (!src || !dst || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) return;
    const float max_x = static_cast<float>(src_w - 1);
    const float max_y = static_cast<float>(src_h - 1);
    for (int y = 0; y < dst_h; ++y) {
        const float fy = static_cast<float>(y);
        for (int x = 0; x < dst_w; ++x) {
            const float fx = static_cast<float>(x);
            const float sx = dst_to_src.m[0] * fx + dst_to_src.m[1] * fy + dst_to_src.m[2];
            const float sy = dst_to_src.m[3] * fx + dst_to_src.m[4] * fy + dst_to_src.m[5];

            const size_t di = (static_cast<size_t>(y) * static_cast<size_t>(dst_w) + static_cast<size_t>(x)) * 3u;
            if (!(sx >= 0.0f && sy >= 0.0f && sx < max_x && sy < max_y)) {
                if (!std::isfinite(sx) || !std::isfinite(sy)) {
                    dst[di + 0] = 0;
                    dst[di + 1] = 0;
                    dst[di + 2] = 0;
                    continue;
                }
                // Clamp in float space before rounding to avoid float-to-int UB on large/Inf coords.
                const float csx = std::clamp(sx, 0.0f, max_x);
                const float csy = std::clamp(sy, 0.0f, max_y);
                const int cx = std::clamp(static_cast<int>(std::lround(csx)), 0, src_w - 1);
                const int cy = std::clamp(static_cast<int>(std::lround(csy)), 0, src_h - 1);
                const size_t si = (static_cast<size_t>(cy) * static_cast<size_t>(src_w) + static_cast<size_t>(cx)) * 3u;
                dst[di + 0] = src[si + 0];
                dst[di + 1] = src[si + 1];
                dst[di + 2] = src[si + 2];
                continue;
            }
            const int x0 = static_cast<int>(std::floor(sx));
            const int y0 = static_cast<int>(std::floor(sy));
            const float tx = sx - static_cast<float>(x0);
            const float ty = sy - static_cast<float>(y0);
            const float w00 = (1.0f - tx) * (1.0f - ty);
            const float w10 = tx * (1.0f - ty);
            const float w01 = (1.0f - tx) * ty;
            const float w11 = tx * ty;

            const size_t i00 = (static_cast<size_t>(y0) * static_cast<size_t>(src_w) + static_cast<size_t>(x0)) * 3u;
            const size_t i10 = i00 + 3u;
            const size_t i01 = i00 + static_cast<size_t>(src_w) * 3u;
            const size_t i11 = i01 + 3u;

            for (size_t c = 0; c < 3; ++c) {
                const float val = w00 * src[i00 + c] + w10 * src[i10 + c] +
                                  w01 * src[i01 + c] + w11 * src[i11 + c];
                dst[di + c] = static_cast<uint8_t>(std::clamp(val + 0.5f, 0.0f, 255.0f));
            }
        }
    }
}

struct Mat4f {
    float d[16] = {1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1};
};

Mat4f mat4_mul(const Mat4f& a, const Mat4f& b) {
    Mat4f r{};
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += a.d[row * 4 + k] * b.d[k * 4 + col];
            }
            r.d[row * 4 + col] = sum;
        }
    }
    return r;
}

bool compute_eye_transform_matrix(const float* lm_data, int left_rot_idx, int right_rot_idx,
                                  const std::vector<int>& subset_idxs, float scale_xy,
                                  int out_size, float out_mat[16]) {
    const Point3f l_pt{lm_data[left_rot_idx * 3] * 0.25f, lm_data[left_rot_idx * 3 + 1] * 0.25f, 1.0f};
    const Point3f r_pt{lm_data[right_rot_idx * 3] * 0.25f, lm_data[right_rot_idx * 3 + 1] * 0.25f, 1.0f};
    if (!std::isfinite(l_pt.x) || !std::isfinite(l_pt.y) ||
        !std::isfinite(r_pt.x) || !std::isfinite(r_pt.y)) {
        return false;
    }
    const float rot_rad = -std::atan2(r_pt.y - l_pt.y, r_pt.x - l_pt.x);

    const float cr = std::cos(rot_rad);
    const float sr = std::sin(rot_rad);
    float min_x = FLT_MAX, min_y = FLT_MAX;
    float max_x = -FLT_MAX, max_y = -FLT_MAX;
    for (int idx : subset_idxs) {
        const float px = lm_data[idx * 3] * 0.25f;
        const float py = lm_data[idx * 3 + 1] * 0.25f;
        if (!std::isfinite(px) || !std::isfinite(py)) return false;
        const float rx = cr * px - sr * py;
        const float ry = sr * px + cr * py;
        min_x = std::min(min_x, rx);
        min_y = std::min(min_y, ry);
        max_x = std::max(max_x, rx);
        max_y = std::max(max_y, ry);
    }
    if (!(max_x >= min_x && max_y >= min_y) ||
        !std::isfinite(min_x) || !std::isfinite(max_x) ||
        !std::isfinite(min_y) || !std::isfinite(max_y)) {
        return false;
    }
    const float crop_w = std::max(max_x - min_x, 1.0f);
    const float crop_h = std::max(max_y - min_y, 1.0f);
    const float mid_rx = 0.5f * (min_x + max_x);
    const float mid_ry = 0.5f * (min_y + max_y);
    // Rotate midpoint back by -rot_rad
    const float crop_x = cr * mid_rx + sr * mid_ry;
    const float crop_y = -sr * mid_rx + cr * mid_ry;

    Mat4f t;
    const Mat4f t_shift{{1, 0, 0, crop_x,  0, 1, 0, crop_y,  0, 0, 1, 0,  0, 0, 0, 1}};
    t = mat4_mul(t, t_shift);
    const float nr = -rot_rad;
    const Mat4f t_rot{{std::cos(nr), -std::sin(nr), 0, 0,
                       std::sin(nr),  std::cos(nr), 0, 0,
                       0, 0, 1, 0,  0, 0, 0, 1}};
    t = mat4_mul(t, t_rot);
    const float sx = scale_xy * crop_w / static_cast<float>(out_size);
    const float sy = scale_xy * crop_h / static_cast<float>(out_size);
    const Mat4f t_scale{{sx, 0, 0, 0,  0, sy, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1}};
    t = mat4_mul(t, t_scale);
    const float half = -0.5f * static_cast<float>(out_size);
    const Mat4f t_shift2{{1, 0, 0, half,  0, 1, 0, half,  0, 0, 1, 0,  0, 0, 0, 1}};
    t = mat4_mul(t, t_shift2);
    for (float v : t.d) {
        if (!std::isfinite(v)) return false;
    }
    std::memcpy(out_mat, t.d, sizeof(t.d));
    return true;
}

void transform_features_bilinear(const float* in_data, int in_h, int in_w, int ch,
                                 const float tmat[16], float* out_data, int out_h, int out_w) {
    const float max_x = static_cast<float>(in_w - 1);
    const float max_y = static_cast<float>(in_h - 1);
    for (int oy = 0; oy < out_h; ++oy) {
        const float foy = static_cast<float>(oy);
        for (int ox = 0; ox < out_w; ++ox) {
            const float fox = static_cast<float>(ox);
            // Matches MediaPipe TransformTensorBilinear layout (y_transform = row 0, x_transform = row 1)
            const float tcy = tmat[0] * fox + tmat[1] * foy + tmat[3];
            const float tcx = tmat[4] * fox + tmat[5] * foy + tmat[7];
            const bool in_bounds = (tcx >= 0.0f && tcx <= max_x && tcy >= 0.0f && tcy <= max_y);
            float* dst = out_data + (oy * out_w + ox) * ch;
            if (!in_bounds) {
                std::memset(dst, 0, static_cast<size_t>(ch) * sizeof(float));
                continue;
            }
            const int x0 = static_cast<int>(std::floor(tcx));
            const int y0 = static_cast<int>(std::floor(tcy));
            const float rx = tcx - static_cast<float>(x0);
            const float ly = tcy - static_cast<float>(y0);

            auto row_ptr = [&](int h_idx, int w_idx) -> const float* {
                if (h_idx < 0 || w_idx < 0 || h_idx >= in_h || w_idx >= in_w) return nullptr;
                return in_data + (h_idx * in_w + w_idx) * ch;
            };
            const float* p11 = row_ptr(x0, y0);
            const float* p12 = row_ptr(x0, y0 + 1);
            const float* p22 = row_ptr(x0 + 1, y0);
            const float* p21 = row_ptr(x0 + 1, y0 + 1);

            const float w11 = (1.0f - rx) * (1.0f - ly);
            const float w12 = ly * (1.0f - rx);
            const float w22 = rx * (1.0f - ly);
            const float w21 = rx * ly;
            for (int c = 0; c < ch; ++c) {
                float val = 0.0f;
                if (p11) val += w11 * p11[c];
                if (p12) val += w12 * p12[c];
                if (p22) val += w22 * p22[c];
                if (p21) val += w21 * p21[c];
                dst[c] = val;
            }
        }
    }
}

bool refine_eye_attention(const ncnn::Net& net, const ncnn::Mat& face_mesh, const ncnn::Mat& features,
                          int left_rot_idx, int right_rot_idx, const std::vector<int>& idxs,
                          const char* input_blob, const char* eye_blob, const char* iris_blob,
                          const Affine2x3& dst_to_src,
                          std::array<Point2f, 16>& eye_contour, Point2f& iris_center) {
    if (face_mesh.empty() || face_mesh.data == nullptr || face_mesh.elemsize != sizeof(float) ||
        features.empty() || features.data == nullptr || features.elemsize != sizeof(float) ||
        features.w != 32 || features.h != 48 || features.c != 48 || features.cstep != 32u * 48u) {
        return false;
    }

    float tmat[16]{};
    if (!compute_eye_transform_matrix(static_cast<const float*>(face_mesh.data),
                                      left_rot_idx, right_rot_idx, idxs, 1.5f, 16, tmat)) {
        return false;
    }

    ncnn::Mat warped(32, 16, 16, sizeof(float));
    if (warped.empty() || warped.data == nullptr ||
        warped.elemsize != sizeof(float) || warped.cstep != 32u * 16u) {
        return false;
    }
    transform_features_bilinear(static_cast<const float*>(features.data), 48, 48, 32,
                                tmat, static_cast<float*>(warped.data), 16, 16);

    ncnn::Extractor ex = net.create_extractor();
    if (ex.input(input_blob, warped) != 0) return false;
    ncnn::Mat eye_mat, iris_mat;
    if (ex.extract(eye_blob, eye_mat) != 0 ||
        eye_mat.empty() || eye_mat.data == nullptr || eye_mat.elemsize != sizeof(float) ||
        eye_mat.c < 1 || eye_mat.h < 16 || eye_mat.w < 2) {
        return false;
    }
    (void)ex.extract(iris_blob, iris_mat);

    const float q11 = tmat[0] * kTransMatrixScale[0];
    const float q12 = tmat[1] * kTransMatrixScale[1];
    const float q13 = tmat[3] * kTransMatrixScale[3];
    const float q21 = tmat[4] * kTransMatrixScale[4];
    const float q22 = tmat[5] * kTransMatrixScale[5];
    const float q23 = tmat[7] * kTransMatrixScale[7];

    auto map_pt = [&](float x, float y) -> Point2f {
        const float cx = x * q11 + y * q12 + q13;
        const float cy = x * q21 + y * q22 + q23;
        return {
            cx * dst_to_src.m[0] + cy * dst_to_src.m[1] + dst_to_src.m[2],
            cx * dst_to_src.m[3] + cy * dst_to_src.m[4] + dst_to_src.m[5],
        };
    };

    const float* eptr = eye_mat.channel(0);
    if (!eptr) return false;
    for (int i = 0; i < 16; ++i) {
        const Point2f pt = map_pt(eptr[i * eye_mat.w + 0], eptr[i * eye_mat.w + 1]);
        if (!is_finite_pt(pt)) return false;
        eye_contour[static_cast<size_t>(i)] = pt;
    }

    if (!iris_mat.empty() && iris_mat.data != nullptr && iris_mat.elemsize == sizeof(float) &&
        iris_mat.c >= 1 && iris_mat.h >= 1 && iris_mat.w >= 2) {
        const float* iptr = iris_mat.channel(0);
        const Point2f pt = iptr ? map_pt(iptr[0], iptr[1]) : Point2f{NAN, NAN};
        if (is_finite_pt(pt)) {
            iris_center = pt;
            return true;
        }
    }
    iris_center = {
        0.5f * (eye_contour[0].x + eye_contour[8].x),
        0.5f * (eye_contour[0].y + eye_contour[8].y),
    };
    return is_finite_pt(iris_center);
}

// Robust 3-pair Eye Aspect Ratio from MediaPipe's 16-point eye contour:
// corners = 0, 8; lower lid = 3, 4, 5; upper lid = 11, 12, 13.
float compute_contour_ear(const std::array<Point2f, 16>& pts) {
    const float horiz = dist2d(pts[0], pts[8]);
    if (!std::isfinite(horiz) || !(horiz >= 2.0f)) return 0.0f;
    const float v1 = dist2d(pts[11], pts[3]);
    const float v2 = dist2d(pts[12], pts[4]);
    const float v3 = dist2d(pts[13], pts[5]);
    const float ear = (v1 + v2 + v3) / (3.0f * horiz);
    return std::isfinite(ear) ? ear : 0.0f;
}

bool load_ncnn_model(ncnn::Net& net, const char* stem, const std::string& models_dir, std::string& err) {
    if (const EmbeddedModelData* emb = find_embedded_model(stem)) {
        if (net.load_param_mem(reinterpret_cast<const char*>(emb->param_data)) != 0) {
            err = std::string("Failed to load embedded ncnn param: ") + stem;
            return false;
        }
        // load_model(const unsigned char*) keeps a zero-copy pointer into .rodata!
        if (net.load_model(emb->bin_data) <= 0) {
            err = std::string("Failed to load embedded ncnn weights: ") + stem;
            return false;
        }
        return true;
    }

    const std::string ppath = models_dir + "/" + stem + ".ncnn.param";
    const std::string bpath = models_dir + "/" + stem + ".ncnn.bin";
    if (net.load_param(ppath.c_str()) != 0 || net.load_model(bpath.c_str()) != 0) {
        err = "Failed to load ncnn model '" + std::string(stem) + "' from " + models_dir;
        return false;
    }
    return true;
}

} // namespace

struct EyeTracker::Impl {
    ncnn::Net blaze;
    ncnn::Net landmark;
    bool ready = false;
    std::vector<uint8_t> crop_rgb;

    // Inter-frame tracked ROI so BlazeFace only runs periodically or when tracking is lost.
    bool has_track = false;
    int frames_since_detect = 0;
    float track_cx = 0.0f;
    float track_cy = 0.0f;
    float track_size = 0.0f;
    float track_rot = 0.0f;
    float track_score = 0.0f;
    int last_w = 0;
    int last_h = 0;
};

EyeTracker::EyeTracker() : impl_(std::make_unique<Impl>()) {}
EyeTracker::~EyeTracker() = default;

bool EyeTracker::is_ready() const noexcept {
    return impl_ && impl_->ready;
}

void EyeTracker::reset() noexcept {
    if (!impl_) return;
    impl_->has_track = false;
    impl_->frames_since_detect = 0;
}

bool EyeTracker::init(int threads, std::string& err, const std::string& models_dir) {
    impl_->ready = false;
    impl_->blaze.clear();
    impl_->landmark.clear();

    const int num_threads = std::clamp(threads, 1, 2);
    impl_->blaze.opt = ncnn::Option();
    impl_->blaze.opt.num_threads = num_threads;
    impl_->blaze.opt.use_vulkan_compute = false;

    impl_->landmark.opt = ncnn::Option();
    impl_->landmark.opt.num_threads = num_threads;
    impl_->landmark.opt.use_vulkan_compute = false;

    if (!load_ncnn_model(impl_->blaze, "blazeface", models_dir, err)) {
        return false;
    }
    if (!load_ncnn_model(impl_->landmark, "face_landmark_with_attention", models_dir, err)) {
        return false;
    }

    impl_->crop_rgb.resize(static_cast<size_t>(kLandmarkInputSize) * kLandmarkInputSize * 3u);
    impl_->ready = true;
    reset();
    return true;
}

bool EyeTracker::process(const uint8_t* rgb, int width, int height, EyeMeasurement& out) {
    out = EyeMeasurement{};
    if (!impl_->ready || !rgb || width < 32 || height < 32) {
        return false;
    }
    if (impl_->last_w != width || impl_->last_h != height) {
        impl_->last_w = width;
        impl_->last_h = height;
        reset();
    }

    constexpr int kRedetectInterval = 8;
    const bool run_detect = !impl_->has_track || (impl_->frames_since_detect >= kRedetectInterval);

    if (run_detect) {
        int w = width;
        int h = height;
        float scale = 1.0f;
        if (w > h) {
            scale = static_cast<float>(kBlazeTargetSize) / static_cast<float>(w);
            w = kBlazeTargetSize;
            h = std::max(1, static_cast<int>(std::lround(static_cast<float>(height) * scale)));
        } else {
            scale = static_cast<float>(kBlazeTargetSize) / static_cast<float>(h);
            h = kBlazeTargetSize;
            w = std::max(1, static_cast<int>(std::lround(static_cast<float>(width) * scale)));
        }

        ncnn::Mat in = ncnn::Mat::from_pixels_resize(rgb, ncnn::Mat::PIXEL_RGB, width, height, w, h);
        if (in.empty() || in.data == nullptr) return false;
        const int wpad = ((w + 31) / 32) * 32 - w;
        const int hpad = ((h + 31) / 32) * 32 - h;
        ncnn::Mat in_pad;
        ncnn::Option pad_opt;
        pad_opt.use_vulkan_compute = false;
        pad_opt.num_threads = 1;
        ncnn::copy_make_border(in, in_pad, hpad / 2, hpad - hpad / 2, wpad / 2, wpad - wpad / 2,
                               ncnn::BORDER_CONSTANT, 0.0f, pad_opt);
        if (in_pad.empty() || in_pad.data == nullptr) return false;
        const float norm_vals[3] = {1.0f / 255.0f, 1.0f / 255.0f, 1.0f / 255.0f};
        in_pad.substract_mean_normalize(nullptr, norm_vals);

        ncnn::Extractor ex = impl_->blaze.create_extractor();
        if (ex.input("data", in_pad) != 0) return false;

        std::vector<FaceBox> proposals;
        {
            ncnn::Mat out8;
            if (ex.extract("stride_8", out8) == 0) {
                static constexpr float kAnchors8[6] = {5.f, 6.f, 10.f, 13.f, 21.f, 26.f};
                generate_proposals(kAnchors8, 8, in_pad.w, in_pad.h, out8, kBlazeProbThresh, proposals);
            }
        }
        {
            ncnn::Mat out16;
            if (ex.extract("stride_16", out16) == 0) {
                static constexpr float kAnchors16[6] = {55.f, 72.f, 225.f, 304.f, 438.f, 553.f};
                generate_proposals(kAnchors16, 16, in_pad.w, in_pad.h, out16, kBlazeProbThresh, proposals);
            }
        }

        if (proposals.empty()) {
            impl_->has_track = false;
            return true;
        }

        std::sort(proposals.begin(), proposals.end(),
                  [](const FaceBox& a, const FaceBox& b) { return a.score > b.score; });

        // NMS and select the most prominent (largest score * area) face
        std::vector<FaceBox> kept;
        for (const FaceBox& p : proposals) {
            bool sup = false;
            for (const FaceBox& k : kept) {
                if (iou(p, k) > kBlazeNmsThresh) {
                    sup = true;
                    break;
                }
            }
            if (!sup) kept.push_back(p);
        }

        const FaceBox* best = &kept.front();
        float best_rank = best->score * std::sqrt(std::max(1.0f, best->w * best->h));
        for (size_t i = 1; i < kept.size(); ++i) {
            const float rank = kept[i].score * std::sqrt(std::max(1.0f, kept[i].w * kept[i].h));
            if (rank > best_rank) {
                best_rank = rank;
                best = &kept[i];
            }
        }

        const float pad_x = static_cast<float>(wpad / 2);
        const float pad_y = static_cast<float>(hpad / 2);
        const float x0 = std::clamp((best->x - pad_x) / scale, 0.0f, static_cast<float>(width - 1));
        const float y0 = std::clamp((best->y - pad_y) / scale, 0.0f, static_cast<float>(height - 1));
        const float x1 = std::clamp((best->x + best->w - pad_x) / scale, 0.0f, static_cast<float>(width - 1));
        const float y1 = std::clamp((best->y + best->h - pad_y) / scale, 0.0f, static_cast<float>(height - 1));

        std::array<Point2f, 5> kps{};
        for (size_t i = 0; i < 5; ++i) {
            kps[i] = {(best->pts[i].x - pad_x) / scale, (best->pts[i].y - pad_y) / scale};
        }

        const float eye_mx = 0.5f * (kps[0].x + kps[1].x);
        const float eye_my = 0.5f * (kps[0].y + kps[1].y);
        const float mouth_mx = 0.5f * (kps[3].x + kps[4].x);
        const float mouth_my = 0.5f * (kps[3].y + kps[4].y);
        // Upright face roll angle: vector from eyes to mouth should point straight down (+Y)
        const float rot = normalize_radians(std::atan2(mouth_my - eye_my, mouth_mx - eye_mx) - kPi * 0.5f);

        const float bw = std::max(8.0f, x1 - x0);
        const float bh = std::max(8.0f, y1 - y0);
        const float next_cx = 0.5f * (x0 + x1);
        const float next_cy = 0.5f * (y0 + y1);
        const float next_size = std::max(bw, bh) * 1.48f;
        if (!std::isfinite(next_cx) || !std::isfinite(next_cy) ||
            !std::isfinite(next_size) || !std::isfinite(rot)) {
            impl_->has_track = false;
            return true;
        }
        impl_->track_cx = next_cx;
        impl_->track_cy = next_cy;
        impl_->track_size = next_size;
        impl_->track_rot = std::clamp(rot, -1.1f, 1.1f);
        impl_->track_score = best->score;
        impl_->has_track = true;
        impl_->frames_since_detect = 0;
    } else {
        ++impl_->frames_since_detect;
    }

    // Extract 192x192 upright aligned face crop
    Affine2x3 dst_to_src;
    make_roi_affine(impl_->track_cx, impl_->track_cy, impl_->track_size, impl_->track_rot,
                    kLandmarkInputSize, dst_to_src);
    warp_rgb_bilinear(rgb, width, height, dst_to_src,
                      impl_->crop_rgb.data(), kLandmarkInputSize, kLandmarkInputSize);

    ncnn::Mat lm_in = ncnn::Mat::from_pixels(impl_->crop_rgb.data(), ncnn::Mat::PIXEL_RGB,
                                             kLandmarkInputSize, kLandmarkInputSize);
    if (lm_in.empty() || lm_in.data == nullptr) return false;
    const float lm_mean[3] = {127.5f, 127.5f, 127.5f};
    const float lm_norm[3] = {1.0f / 127.5f, 1.0f / 127.5f, 1.0f / 127.5f};
    lm_in.substract_mean_normalize(lm_mean, lm_norm);

    ncnn::Extractor lm_ex = impl_->landmark.create_extractor();
    if (lm_ex.input("net/input", lm_in) != 0) return false;
    ncnn::Mat face_mesh, features;
    if (lm_ex.extract("net/output", face_mesh) != 0 ||
        face_mesh.empty() || face_mesh.data == nullptr ||
        face_mesh.elemsize != sizeof(float) || face_mesh.total() < 468u * 3u) {
        impl_->has_track = false;
        return true;
    }
    const bool has_features =
        (lm_ex.extract("net/features", features) == 0 &&
         !features.empty() && features.data != nullptr &&
         features.elemsize == sizeof(float) &&
         features.w == 32 && features.h == 48 && features.c == 48 &&
         features.cstep == 32u * 48u);

    const float* lm_ptr = static_cast<const float*>(face_mesh.data);
    for (int i = 0; i < 468 * 3; ++i) {
        if (!std::isfinite(lm_ptr[i])) {
            impl_->has_track = false;
            return true;
        }
    }
    auto mesh_pt = [&](int idx) -> Point2f {
        const float x = lm_ptr[idx * 3];
        const float y = lm_ptr[idx * 3 + 1];
        return {
            x * dst_to_src.m[0] + y * dst_to_src.m[1] + dst_to_src.m[2],
            x * dst_to_src.m[3] + y * dst_to_src.m[4] + dst_to_src.m[5],
        };
    };

    // Refine both eyes with attention heads for sub-pixel eyelid closure accuracy
    std::array<Point2f, 16> subj_right_eye{};
    std::array<Point2f, 16> subj_left_eye{};
    Point2f subj_right_iris{};
    Point2f subj_left_iris{};

    bool refined_ok = false;
    if (has_features) {
        const bool ok_r = refine_eye_attention(impl_->landmark, face_mesh, features,
                                               33, 133, kSubjectRightEyeIdxs,
                                               "left/input", "left/eye", "left/iris",
                                               dst_to_src, subj_right_eye, subj_right_iris);
        const bool ok_l = refine_eye_attention(impl_->landmark, face_mesh, features,
                                               362, 263, kSubjectLeftEyeIdxs,
                                               "right/input", "right/eye", "right/iris",
                                               dst_to_src, subj_left_eye, subj_left_iris);
        refined_ok = ok_r && ok_l;
    }
    if (!refined_ok) {
        for (size_t i = 0; i < 16; ++i) {
            subj_right_eye[i] = mesh_pt(kSubjectRightEyeIdxs[i]);
            subj_left_eye[i] = mesh_pt(kSubjectLeftEyeIdxs[i]);
        }
        subj_right_iris = {0.5f * (subj_right_eye[0].x + subj_right_eye[8].x),
                           0.5f * (subj_right_eye[0].y + subj_right_eye[8].y)};
        subj_left_iris = {0.5f * (subj_left_eye[0].x + subj_left_eye[8].x),
                          0.5f * (subj_left_eye[0].y + subj_left_eye[8].y)};
    }

    // Update tight face bounds and smoothly follow head motion for next frame
    float min_x = FLT_MAX, min_y = FLT_MAX, max_x = -FLT_MAX, max_y = -FLT_MAX;
    for (int i = 0; i < 468; ++i) {
        const Point2f p = mesh_pt(i);
        if (!is_finite_pt(p)) {
            impl_->has_track = false;
            return true;
        }
        min_x = std::min(min_x, p.x);
        min_y = std::min(min_y, p.y);
        max_x = std::max(max_x, p.x);
        max_y = std::max(max_y, p.y);
    }
    const float fw = max_x - min_x;
    const float fh = max_y - min_y;
    const float eye_dist_px = dist2d(subj_left_iris, subj_right_iris);
    const bool valid_bounds =
        std::isfinite(min_x) && std::isfinite(max_x) &&
        std::isfinite(min_y) && std::isfinite(max_y) &&
        std::isfinite(fw) && std::isfinite(fh) &&
        std::isfinite(eye_dist_px) &&
        is_finite_pt(subj_left_iris) && is_finite_pt(subj_right_iris) &&
        fw >= 16.0f && fh >= 16.0f && eye_dist_px >= 6.0f &&
        min_x <= static_cast<float>(width) && max_x >= 0.0f &&
        min_y <= static_cast<float>(height) && max_y >= 0.0f;
    if (!valid_bounds) {
        impl_->has_track = false;
        return true;
    }

    // Smoothly track next-frame ROI from refined 468 landmarks
    const float next_rot = normalize_radians(
        std::atan2(subj_left_iris.y - subj_right_iris.y, subj_left_iris.x - subj_right_iris.x));
    if (!std::isfinite(next_rot)) {
        impl_->has_track = false;
        return true;
    }
    impl_->track_cx = 0.5f * (min_x + max_x);
    impl_->track_cy = 0.5f * (min_y + max_y);
    impl_->track_size = std::max(fw, fh) * 1.42f;
    impl_->track_rot = std::clamp(next_rot, -1.1f, 1.1f);

    const float inv_w = 1.0f / static_cast<float>(width);
    const float inv_h = 1.0f / static_cast<float>(height);

    out.face_found = true;
    out.face_score = impl_->track_score;
    out.face_x = std::clamp(min_x * inv_w, 0.0f, 1.0f);
    out.face_y = std::clamp(min_y * inv_h, 0.0f, 1.0f);
    out.face_w = std::clamp(fw * inv_w, 0.0f, 1.0f);
    out.face_h = std::clamp(fh * inv_h, 0.0f, 1.0f);

    out.left_ear = compute_contour_ear(subj_left_eye);
    out.right_ear = compute_contour_ear(subj_right_eye);
    out.left_eye_x = std::clamp(subj_left_iris.x * inv_w, 0.0f, 1.0f);
    out.left_eye_y = std::clamp(subj_left_iris.y * inv_h, 0.0f, 1.0f);
    out.right_eye_x = std::clamp(subj_right_iris.x * inv_w, 0.0f, 1.0f);
    out.right_eye_y = std::clamp(subj_right_iris.y * inv_h, 0.0f, 1.0f);
    out.eye_span = eye_dist_px * inv_w;
    out.head_roll = next_rot;

    // Export all 468 3D Face Mesh landmarks in normalized screen UVs + normalized Z relief
    for (int i = 0; i < 468; ++i) {
        const Point2f p = mesh_pt(i);
        const size_t o = static_cast<size_t>(i) * 3u;
        out.landmarks[o + 0] = std::clamp(p.x * inv_w, 0.0f, 1.0f);
        out.landmarks[o + 1] = std::clamp(p.y * inv_h, 0.0f, 1.0f);
        out.landmarks[o + 2] = lm_ptr[i * 3 + 2] / static_cast<float>(kLandmarkInputSize);
    }
    for (size_t i = 0; i < 16; ++i) {
        out.left_eye_contour[i * 2 + 0] = std::clamp(subj_left_eye[i].x * inv_w, 0.0f, 1.0f);
        out.left_eye_contour[i * 2 + 1] = std::clamp(subj_left_eye[i].y * inv_h, 0.0f, 1.0f);
        out.right_eye_contour[i * 2 + 0] = std::clamp(subj_right_eye[i].x * inv_w, 0.0f, 1.0f);
        out.right_eye_contour[i * 2 + 1] = std::clamp(subj_right_eye[i].y * inv_h, 0.0f, 1.0f);
    }

    // Speech openness (distance between inner upper lip #13 and lower lip #14, normalized by eye span)
    const float lip_gap = dist2d(mesh_pt(13), mesh_pt(14));
    out.mouth_open = std::clamp((lip_gap / std::max(eye_dist_px, 6.0f) - 0.03f) * 3.8f, 0.0f, 1.2f);

    // Eyebrow lift (vertical distance from mid-eyebrows #105/#334 to upper eyelids #159/#386)
    const float brow_d = 0.5f * (dist2d(mesh_pt(105), mesh_pt(159)) + dist2d(mesh_pt(334), mesh_pt(386)));
    out.brow_raise = std::clamp((brow_d / std::max(eye_dist_px, 6.0f) - 0.20f) * 5.2f, 0.0f, 1.2f);
    return true;
}

} // namespace camfx
