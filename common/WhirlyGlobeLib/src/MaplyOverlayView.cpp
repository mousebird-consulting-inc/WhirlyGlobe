/*  MaplyOverlayView.cpp
 *  WhirlyGlobeLib
 *
 *  Created by Tim Sylvester on 8/22/2023
 *  Copyright 2023-2023 mousebird consulting
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *  http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

#import "Platform.h"
#import "MaplyOverlayView.h"

#import <algorithm>
#import <cmath>

using namespace Eigen;
using namespace WhirlyKit;

namespace {

constexpr int kWorldSpan = 8;
constexpr double kClipWEpsilon = 1.0e-6;

void addInFront(const Vector4d& clip, MbrD& mbr) {
    if ((clip.w() > kClipWEpsilon) && std::isfinite(clip.w())) {
        const double x = clip.x() / clip.w();
        const double y = clip.y() / clip.w();
        if (std::isfinite(x) && std::isfinite(y)) {
            mbr.addPoint(Point2d(x, y));
        }
    }
}

// Keep the portion of an edge that is in front of the camera.
void addClippedEdge(const Vector4d& a, const Vector4d& b, MbrD& mbr) {
    const bool aFront = (a.w() > kClipWEpsilon) && std::isfinite(a.w());
    const bool bFront = (b.w() > kClipWEpsilon) && std::isfinite(b.w());
    if (aFront) {
        addInFront(a, mbr);
    }
    if (bFront) {
        addInFront(b, mbr);
    }
    if (aFront != bFront) {
        const double denom = b.w() - a.w();
        if (std::abs(denom) >= 1.0e-12) {
            const double t = (kClipWEpsilon - a.w()) / denom;
            if ((t > 0.0) && (t < 1.0)) {
                addInFront(a + (t * (b - a)), mbr);
            }
        }
    }
}

// `normToClip` maps normalized mercator to clip. The quad is one world copy,
// expanded in x by the overlap margin.
bool normalizedQuadOnScreen(const Matrix4d& normToClip, const double x0, const double x1) {
    const Vector4d corners[4] = {
        normToClip * Vector4d(x0, 0.0, 0.0, 1.0),
        normToClip * Vector4d(x1, 0.0, 0.0, 1.0),
        normToClip * Vector4d(x1, 1.0, 0.0, 1.0),
        normToClip * Vector4d(x0, 1.0, 0.0, 1.0),
    };
    MbrD projected;
    addClippedEdge(corners[0], corners[1], projected);
    addClippedEdge(corners[1], corners[2], projected);
    addClippedEdge(corners[2], corners[3], projected);
    addClippedEdge(corners[3], corners[0], projected);
    const MbrD screen(-1.0, -1.0, 1.0, 1.0);
    return projected.valid() ? projected.overlaps(screen) : false;
}

} // namespace

namespace Maply {

MapOverlayView::MapOverlayView(WhirlyKit::CoordSystemDisplayAdapter* inCoordAdapter)
    : MapView(inCoordAdapter),
      modelMatrix(Matrix4d::Identity()),
      viewMatrix(Matrix4d::Identity()),
      toNorm(Matrix4d::Identity()),
      mercatorMode(false),
      renderWorldCopies(true),
      dispLlX(-M_PI),
      dispUrX(M_PI),
      spanX(2.0 * M_PI) {
    buildToNorm();
}

MapOverlayView::MapOverlayView(const MapOverlayView& that)
    : MapView(that),
      modelMatrix(that.modelMatrix),
      viewMatrix(that.viewMatrix),
      toNorm(that.toNorm),
      mercatorMode(that.mercatorMode),
      renderWorldCopies(that.renderWorldCopies),
      dispLlX(that.dispLlX),
      dispUrX(that.dispUrX),
      spanX(that.spanX) {}

void MapOverlayView::buildToNorm() {
    Point3d boundsLl(-M_PI, -M_PI, 0.0);
    Point3d boundsUr(M_PI, M_PI, 0.0);
    const bool haveBounds = coordAdapter && coordAdapter->getDisplayBounds(boundsLl, boundsUr) &&
                            (boundsUr.x() > boundsLl.x()) && (boundsUr.y() > boundsLl.y());
    const Point3d ll = haveBounds ? boundsLl : Point3d(-M_PI, -M_PI, 0.0);
    const Point3d ur = haveBounds ? boundsUr : Point3d(M_PI, M_PI, 0.0);

    dispLlX = ll.x();
    dispUrX = ur.x();
    spanX = ur.x() - ll.x();
    const double spanY = ur.y() - ll.y();

    // Display +y is north. Normalized mercator +y is south, so flip y.
    //   nx = (x - ll.x) / spanX
    //   ny = (ur.y - y) / spanY
    const Affine3d scale(Scaling(1.0 / spanX, -1.0 / spanY, 1.0));
    const Affine3d shift(Translation3d(-ll.x(), -ur.y(), 0.0));
    toNorm = (scale * shift).matrix();
}

Eigen::Matrix4d MapOverlayView::calcModelMatrix() const {
    return modelMatrix;
}

Eigen::Matrix4d MapOverlayView::calcViewMatrix() const {
    return viewMatrix;
}

Eigen::Matrix4d MapOverlayView::calcProjectionMatrix(const WhirlyKit::Point2f, const float) const {
    return Matrix4d::Identity();
}

void MapOverlayView::getOffsetMatrices(Matrix4dVector& offsetMatrices,
                                       const WhirlyKit::Point2f&,
                                       const float bufferX) const {
    if (mercatorMode && renderWorldCopies) {
        int minWrap = 0;
        int maxWrap = -1;
        const auto mark = [&](const int w) {
            if (w >= -kWorldSpan && w <= kWorldSpan) {
                const bool first = maxWrap < minWrap;
                minWrap = first ? w : std::min(minWrap, w);
                maxWrap = first ? w : std::max(maxWrap, w);
            }
        };

        const double margin = (spanX > 0.0) ? (std::max(0.0, (double)bufferX) / spanX) : 0.0;
        for (int w = -kWorldSpan; w <= kWorldSpan; ++w) {
            const double x0 = (double)w - margin;
            const double x1 = (double)w + 1.0 + margin;
            if (normalizedQuadOnScreen(viewMatrix, x0, x1)) {
                mark(w);
            }
        }

        const int firstWrap = (maxWrap < minWrap) ? 0 : minWrap;
        const int lastWrap = (maxWrap < minWrap) ? 0 : maxWrap;
        for (int w = firstWrap; w <= lastWrap; ++w) {
            offsetMatrices.push_back(Affine3d(Translation3d((double)w, 0.0, 0.0)).matrix());
        }
    } else {
        offsetMatrices.push_back(Matrix4d::Identity());
    }
}

void MapOverlayView::assignMatrix(const Eigen::Matrix4d& mat) {
    mercatorMode = false;
    modelMatrix = mat;
    viewMatrix = Matrix4d::Identity();
    runViewUpdates();
}

void MapOverlayView::assignMercatorMatrix(const Eigen::Matrix4d& mercatorToClip) {
    mercatorMode = true;
    modelMatrix = toNorm;
    viewMatrix = mercatorToClip;
    wrap = wrap || renderWorldCopies;
    runViewUpdates();
}

void MapOverlayView::setRenderWorldCopies(const bool renderCopies) {
    renderWorldCopies = renderCopies;
}

void MapOverlayView::setLoc(const WhirlyKit::Point3d&, const bool) {}

void MapOverlayView::setRotAngle(const double, const bool) {}

double MapOverlayView::wrapDisplayX(const double x) const {
    const bool canWrap = (spanX > 0.0) && std::isfinite(x);
    const double mod = canWrap ? std::fmod(x - dispLlX, spanX) : 0.0;
    const double shifted = (mod < 0.0) ? (mod + spanX) : mod;
    const double n = (shifted >= spanX) ? 0.0 : shifted;
    return canWrap ? (dispLlX + n) : x;
}

bool MapOverlayView::pointOnPlaneFromScreen(const WhirlyKit::Point2f pt,
                                            const Eigen::Matrix4d* transform,
                                            const WhirlyKit::Point2f& frameSize,
                                            WhirlyKit::Point3d* hit,
                                            const bool clip) {
    (void)transform;
    (void)clip;

    // The argument is often only the model matrix. Invert the wrap-0 product so a
    // click on a side copy comes back shifted by whole worlds, then wrap x.
    bool found = false;
    if (hit && frameSize.x() > 0 && frameSize.y() > 0) {
        const Matrix4d full = viewMatrix * modelMatrix;
        const double det = full.determinant();
        // Skip the inverse when the matrix is singular or non-finite.
        if (std::isfinite(det) && (std::abs(det) >= 1.0e-18)) {
            const Matrix4d fullInv = full.inverse();
            const Point2d frustPt((2 * pt.x() / frameSize.x()) - 1, (2 * pt.y() / frameSize.y()) - 1);
            const Vector4d clipPt = fullInv * Vector4d(frustPt.x(), frustPt.y(), 1.0, 1.0);
            const bool finiteW = std::abs(clipPt.w()) > 1.0e-12;
            const Vector4d modelPt = finiteW ? Vector4d(clipPt / clipPt.w()) : clipPt;
            if (finiteW && std::isfinite(modelPt.x()) && std::isfinite(modelPt.y())) {
                hit->x() = mercatorMode ? wrapDisplayX(modelPt.x()) : modelPt.x();
                hit->y() = modelPt.y();
                found = true;
            }
        }
    }
    return found;
}
} // namespace Maply
