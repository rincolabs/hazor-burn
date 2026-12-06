#pragma once

// Runtime binding to the prebuilt PDFium that reads .pdf/.ai geometry.
//
// PDFium is RESOLVED, not linked -- see the PDFium block in CMakeLists.txt for
// why (in short: nothing enters the link line, so the MinGW cross build needs
// no import library, and a missing library costs the PDF format instead of the
// whole executable).
//
// The entry points below are typed by `decltype` of the vendor declaration
// itself, so there is no hand-written prototype anywhere in this repository
// that could drift from the header and call through a wrong signature. That is
// also why `decltype(f)*` is used rather than `decltype(&f)`: naming the
// function TYPE never takes its address, and taking the address of one of
// these on Windows -- where the header declares them __declspec(dllimport) --
// is exactly what would demand the import library this design avoids.

#include "fpdf_edit.h"
#include "fpdfview.h"

#include <QString>

// Every PDFium entry point the importer uses. One list, three expansions
// (member, resolve, name), so an entry can never be half-added.
#define HAZOR_PDFIUM_FUNCTIONS(X)   \
    X(FPDF_InitLibrary)             \
    X(FPDF_LoadMemDocument64)       \
    X(FPDF_CloseDocument)           \
    X(FPDF_GetLastError)            \
    X(FPDF_GetPageCount)            \
    X(FPDF_LoadPage)                \
    X(FPDF_ClosePage)               \
    X(FPDF_GetPageWidthF)           \
    X(FPDF_GetPageHeightF)          \
    X(FPDF_GetPageBoundingBox)      \
    X(FPDFPage_GetRotation)         \
    X(FPDFPage_CountObjects)        \
    X(FPDFPage_GetObject)           \
    X(FPDFPageObj_GetType)          \
    X(FPDFPageObj_GetMatrix)        \
    X(FPDFPageObj_GetIsActive)      \
    X(FPDFPath_CountSegments)       \
    X(FPDFPath_GetPathSegment)      \
    X(FPDFPath_GetDrawMode)         \
    X(FPDFPathSegment_GetPoint)     \
    X(FPDFPathSegment_GetType)      \
    X(FPDFPathSegment_GetClose)     \
    X(FPDFPageObj_GetFillColor)     \
    X(FPDFPageObj_GetStrokeColor)   \
    X(FPDFPageObj_GetStrokeWidth)   \
    X(FPDFFormObj_CountObjects)     \
    X(FPDFFormObj_GetObject)

// The pointer types, derived from the vendor declarations. They have to be
// named OUT here rather than spelled inline in the struct: a member called
// FPDF_LoadPage whose own type says `decltype(FPDF_LoadPage)` would change
// what that name means partway through the class scope, which C++ forbids
// ([basic.class.scope]) and GCC rejects outright.
namespace pdfium_fn {
#define HAZOR_PDFIUM_ALIAS(name) using Fn_##name = decltype(name)*;
HAZOR_PDFIUM_FUNCTIONS(HAZOR_PDFIUM_ALIAS)
#undef HAZOR_PDFIUM_ALIAS
} // namespace pdfium_fn

struct PdfiumApi {
#define HAZOR_PDFIUM_DECLARE(name) pdfium_fn::Fn_##name name = nullptr;
    HAZOR_PDFIUM_FUNCTIONS(HAZOR_PDFIUM_DECLARE)
#undef HAZOR_PDFIUM_DECLARE
};

// The resolved API, or nullptr when the library is absent or incomplete.
// Resolved once on first call, and FPDF_InitLibrary() is called exactly once
// with it. Safe to call from any thread.
//
// A nullptr here is not an error path: the PDF adapter simply does not
// register, so .pdf/.ai disappear from the import filter rather than failing
// at import time (see registerDefaultVectorImportAdapters()).
const PdfiumApi* pdfiumApi();

// Where the loader looked and what went wrong, for the one qInfo/qWarning the
// application logs about PDF support. Empty until pdfiumApi() has run.
QString pdfiumLoadDiagnostic();
