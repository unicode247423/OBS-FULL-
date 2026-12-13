// AI Game Booster — tema visual (oscuro, profundidad, acentos discretos). Copyright (C) 2026 Nathanael Diaz.
#pragma once
#include "../core/model.h"
#include <QColor>
#include <QString>

namespace theme {
inline const QColor bg(0x0a, 0x0c, 0x11), nav(0x08, 0x0a, 0x0e), panelTop(0x16, 0x1a, 0x23), panelBot(0x10, 0x13, 0x1a),
	border(0x22, 0x28, 0x35), grid(0x1d, 0x22, 0x2d), text(0xe8, 0xeb, 0xf2), dim(0x8b, 0x93, 0xa7), faint(0x5b, 0x63, 0x76);
inline const QColor accent(0x3e, 0xe6, 0xb0), cpu(0x38, 0xbd, 0xf8), gpu(0xa7, 0x8b, 0xfa), ram(0xf4, 0x72, 0xb6), vram(0xc0, 0x84, 0xfc),
	temp(0xfb, 0x92, 0x3c), power(0xfa, 0xcc, 0x15), fan(0x2d, 0xd4, 0xbf), disk(0x60, 0xa5, 0xfa), clock(0x4a, 0xde, 0x80);
inline const QColor sReal(0x3e, 0xe6, 0xb0), sUnavail(0x7c, 0x86, 0x9b), sUnsupported(0x5b, 0x64, 0x77), sError(0xf8, 0x71, 0x71),
	sStale(0xfb, 0xbf, 0x24);

inline QColor state(agb::Status s)
{
	switch (s) {
	case agb::Status::Real: return sReal;
	case agb::Status::Unavailable: return sUnavail;
	case agb::Status::Unsupported: return sUnsupported;
	case agb::Status::Error: return sError;
	case agb::Status::Stale: return sStale;
	}
	return dim;
}

// paleta de series para gráficas con varias líneas
inline QColor series(int i)
{
	static const QColor c[] = {QColor(0x38, 0xbd, 0xf8), QColor(0xa7, 0x8b, 0xfa), QColor(0xfb, 0x92, 0x3c), QColor(0x3e, 0xe6, 0xb0),
				   QColor(0xf4, 0x72, 0xb6), QColor(0xfa, 0xcc, 0x15), QColor(0x60, 0xa5, 0xfa), QColor(0xf8, 0x71, 0x71)};
	return c[i % 8];
}

inline const char *styleSheet()
{
	return R"(
QWidget { color:#e8ebf2; font-family:'Segoe UI Variable Text','Segoe UI'; font-size:13px; }
#root, QStackedWidget, QScrollArea, #pageBody { background:#0a0c11; border:none; }
QLabel { background:transparent; }
#side { background:#080a0e; border-right:1px solid #1a1f29; }
#nav { background:transparent; border:none; padding:6px 0; outline:0; }
#nav::item { padding:8px 14px; margin:1px 8px; border-radius:8px; color:#9aa3b6; }
#nav::item:selected { background:qlineargradient(x1:0,y1:0,x2:1,y2:0, stop:0 rgba(62,230,176,40), stop:1 rgba(62,230,176,8)); color:#e8ebf2; }
#nav::item:hover:!selected { background:#11151c; color:#e8ebf2; }
#brand { background:transparent; }
#h1 { font-family:'Segoe UI Variable Display','Segoe UI'; font-size:24px; font-weight:600; background:transparent; }
#dim { color:#8b93a7; background:transparent; }
#faint { color:#5b6376; background:transparent; font-size:11px; }
#cardTitle { color:#8b93a7; font-size:11px; font-weight:600; letter-spacing:1.2px; background:transparent; }
#big { font-family:'Segoe UI Variable Display','Segoe UI'; font-size:32px; font-weight:600; background:transparent; }
#unit { color:#8b93a7; font-size:14px; background:transparent; }
#rowLabel { color:#8b93a7; background:transparent; }
#rowValue { background:transparent; }
QPushButton#seg { background:#12161e; color:#9aa3b6; border:1px solid #222835; padding:5px 12px; border-radius:7px; }
QPushButton#seg:checked { background:#1a2a26; color:#3ee6b0; border:1px solid #2b5b4c; }
QPushButton#seg:hover:!checked { color:#e8ebf2; }
QPushButton#seg:disabled { color:#4b5263; border-color:#1a1f29; }
QTableWidget { background:#10131a; alternate-background-color:#131720; gridline-color:#1d222d; border:1px solid #1f2430; border-radius:10px; selection-background-color:#1a2f29; }
QHeaderView::section { background:#141822; color:#8b93a7; border:none; border-bottom:1px solid #1f2430; padding:7px; font-weight:600; }
QScrollBar:vertical { background:transparent; width:10px; margin:2px; } QScrollBar::handle:vertical { background:#262c39; border-radius:4px; min-height:30px; }
QScrollBar::add-line, QScrollBar::sub-line { height:0; width:0; }
QScrollBar:horizontal { background:transparent; height:10px; margin:2px; } QScrollBar::handle:horizontal { background:#262c39; border-radius:4px; }
QToolTip { background:#151a23; color:#e8ebf2; border:1px solid #2a3140; padding:6px; border-radius:6px; }
)";
}
} // namespace theme
