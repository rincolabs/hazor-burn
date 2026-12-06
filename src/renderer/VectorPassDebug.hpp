#pragma once

#include <QDebug>
#include <QtGlobal>

/*
 * Vector-pass tracing (VEC_DEBUG=1 / =2).
 *
 * The vector pass spans four files that each hold one half of a question the
 * other cannot answer: the store knows whether pixels were painted, the GL side
 * knows whether they were uploaded and drawn, the compositors know which nodes
 * they handed over. Tracing them through one flag is what makes a single log
 * attributable — "the store painted 3 objects, the texture got 1" is a finding,
 * "objects disappear" is not.
 *
 * Levels: 1 = one block per frame (path taken, store decision, counts,
 * upload). 2 = adds a line per node, on both sides of the hand-off.
 *
 * Same idiom as BLEND_DEBUG in LayerCompositor.cpp: the "<<" chain is only
 * evaluated when the level is high enough, so the hot path pays one int
 * comparison.
 */
namespace render {
inline const int gVecDebug = qEnvironmentVariableIntValue("VEC_DEBUG");
}

#define VECDBG()  if (render::gVecDebug < 1) {} else qDebug().nospace() << "[VEC] "
#define VECDBG2() if (render::gVecDebug < 2) {} else qDebug().nospace() << "[VEC]   "
