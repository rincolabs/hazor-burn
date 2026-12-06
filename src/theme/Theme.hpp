#pragma once

#include <QObject>
#include <QColor>
#include <QString>
#include "QtTheme.hpp"

struct SemanticOperationColorTokens {
    QColor base;
    QColor variant1;
    QColor variant2;
};

class Theme : public QObject
{
    Q_OBJECT

public:
    // ── Background ──
    QColor colorBackgroundPrimary;
    QColor colorBackgroundSecondary;
    QColor colorBackgroundTertiary;

    // ── Surface ──
    QColor colorSurface;
    QColor colorSurfaceDark;
    QColor colorSurfaceHover;
    QColor colorSurfacePressed;
    QColor colorSurfaceSelected;
    QColor colorSurfaceRow;
    QColor colorPanelBackground;

    // ── Text ──
    QColor colorTextPrimary;
    QColor colorTextBright;
    QColor colorTextSecondary;
    QColor colorTextDisabled;
    QColor colorTextInverted;

    // ── Border ──
    QColor colorBorder;
    QColor colorBorderLight;
    QColor colorBorderFocus;

    // ── Accent ──
    QColor colorAccent;
    QColor colorAccentHover;
    QColor colorAccentPressed;
    QColor colorTextSelection;

    // ── Operation Flow ──
    // Laser/CAM actions use a warm interaction accent that is deliberately
    // distinct from the application's general selection accent. Type identity
    // uses the fixed semantic tokens below, never status or neutral colours.
    QColor colorOperationAccent;
    QColor colorOperationAccentHover;
    QColor colorOperationAccentPressed;
    QColor colorOperationCardSurface;
    QColor colorOperationCardSelectedSurface;
    QColor colorOperationBadgeSurface;
    // One token per identity the user can see: the two line-only processes,
    // plus Engrave once per mode (OperationSemanticColors.hpp's families).
    SemanticOperationColorTokens colorOperationCut;
    SemanticOperationColorTokens colorOperationScore;
    SemanticOperationColorTokens colorOperationEngraveLine;
    SemanticOperationColorTokens colorOperationEngraveFill;
    SemanticOperationColorTokens colorOperationEngraveFillOffset;
    SemanticOperationColorTokens colorOperationEngraveImage;

    // ── Status ──
    QColor colorDanger;
    QColor colorDangerHover;
    QColor colorWarning;
    QColor colorSuccess;

    // Widgets
    QColor colorHistogramBackdrop;


    // ── Spacing (px) ──
    int spaceXS = 2;
    int spaceSM = 6;
    int spaceMD = 8;
    int spaceLG = 12;
    int spaceXL = 16;
    int spaceXXL = 24;

    // ── Radius (px) ──
    int radiusSM = 2;
    int radiusMD = 4;
    int radiusLG = 6;

    // ── Border width ──
    int borderThinWidth = 1;
    int borderNormalWidth = 1;

    // ── Typography ──
    QString fontFamily = QStringLiteral("Inter");
    QString fontFamilyMono = QStringLiteral("JetBrains Mono");

    int fontSizeXS = 10;
    int fontSizeSM = 11;
    int fontSizeMD = 12;
    int fontSizeLG = 13;

    // int fontSizeXS = 8;
    // int fontSizeSM = 8;
    // int fontSizeMD = 9;
    // int fontSizeLG = 10;

    // ── Splash screen ──
    QColor colorSplashBackground;
    QColor colorSplashBorder;
    QColor colorSplashProgressTrack;
    QColor colorSplashProgressStart;
    QColor colorSplashProgressEnd;
    QColor colorSplashText;
    QColor colorSplashVersion;

    // ── Icon ──
    float iconOpacity = 0.90f;
    // float iconOpacity = 0.65f;

    // ── Canvas (OpenGL clear color) ──
    QColor canvasBackground = QColor("#111315");
    // Dot pattern painted over the pasteboard area around the canvas.
    QColor canvasDotColor = QColor("#1f2123");
    // Fills the whole GPUViewport (the page and the infinite pasteboard
    // around it alike, Inkscape-style) — independent of canvasBackground,
    // which ImagePreviewView's own pasteboard still reads.
    QColor viewportBackground = QColor("#ffffff");
    // Outlines the page against the desk — the only edge there is, since the
    // two are both white and the page casts no shadow.
    QColor canvasPageBorder = QColor("#000000");
    // Contour colour for vector shapes/text with no assigned operation in CAM mode.
    QColor canvasCamUnassigned = QColor("#000000");
    QColor colorTransformHandle = QColor("#757575");

    // ── Component-based theme (populated by subclasses) ──
    QtTheme m_componentTheme;

    virtual void populateComponentTheme();

    const QtTheme& componentTheme() const { return m_componentTheme; }

    // ── Generated stylesheets ──
    QString globalStyleSheet() const;
    QString titleBarStyleSheet() const;
    QString layerPanelStyleSheet() const;
    QString layerItemDelegateEditorStyleSheet() const;
    QString historyPanelStyleSheet() const;
    QString agentConfigDialogStyleSheet() const;
    QString brushDynamicsStyleSheet() const;
    QString exportDialogStyleSheet() const;
    QString appDialogStyleSheet() const;

signals:
    void changed();

protected:
    explicit Theme(QObject* parent = nullptr);
};
