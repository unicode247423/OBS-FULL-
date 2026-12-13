// AI Game Booster — componentes visuales. Copyright (C) 2026 Nathanael Diaz. Todos los derechos reservados.
#include "widgets.h"
#include "icons.h"
#include "theme.h"

#include <QButtonGroup>
#include <QDateTime>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QResizeEvent>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

using namespace agb;

namespace ui {

QString qs(const std::string &s) { return QString::fromUtf8(s.c_str()); }

QString num(double v, int dec)
{
	return QLocale(QLocale::Spanish).toString(v, 'f', dec);
}

QString fmt(const Reading &r, int dec)
{
	if (r.status != Status::Real)
		return QString::fromUtf8(status_label(r.status));
	if (r.unit == "P")
		return "P" + QString::number((int)r.value);
	if (r.unit == "B/s")
		return bytesRate(r.value);
	return num(r.value, dec) + (r.unit.empty() ? QString() : " " + qs(r.unit));
}

QString clockText(uint64_t t)
{
	if (!t)
		return "—";
	return QDateTime::fromMSecsSinceEpoch((qint64)t).toString("HH:mm:ss");
}

QString tip(const Reading &in, uint64_t now)
{
	const Reading r = effective(in, now);
	QString t = "Estado: " + QString::fromUtf8(status_label(r.status));
	if (r.status == Status::Real || r.status == Status::Stale) {
		t += "\nValor: " + num(r.value, 2) + " " + qs(r.unit);
		t += "\nCalidad: " + QString::fromUtf8(quality_name(r.quality));
	}
	if (!r.source.empty())
		t += "\nFuente: " + qs(r.source);
	if (r.t_ms) {
		t += "\nHora: " + clockText(r.t_ms);
		if (now > r.t_ms)
			t += QString(" (hace %1 s)").arg(num((now - r.t_ms) / 1000.0, 1));
		t += QString("\nValidez: %1 s").arg(num(r.valid_ms / 1000.0, 0));
	}
	if (!r.note.empty())
		t += "\n" + qs(r.note);
	return t;
}

QString bytesRate(double bps)
{
	if (bps < 1024)
		return num(bps, 0) + " B/s";
	if (bps < 1048576)
		return num(bps / 1024, 0) + " KB/s";
	return num(bps / 1048576, 1) + " MB/s";
}

// =================================================================== Panel
Panel::Panel(QWidget *p, QColor glow) : QFrame(p), glow_(glow)
{
	setAttribute(Qt::WA_StyledBackground, false);
}
void Panel::setGlow(QColor c)
{
	glow_ = c;
	update();
}
void Panel::paintEvent(QPaintEvent *)
{
	QPainter g(this);
	g.setRenderHint(QPainter::Antialiasing);
	QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
	QPainterPath path;
	path.addRoundedRect(r, 14, 14);
	QLinearGradient bgG(r.topLeft(), r.bottomLeft());
	bgG.setColorAt(0, theme::panelTop);
	bgG.setColorAt(1, theme::panelBot);
	g.fillPath(path, bgG);
	if (glow_.isValid()) {
		QRadialGradient rg(QPointF(r.left() + 30, r.top()), std::max(160.0, r.width() * 0.7));
		QColor c = glow_;
		c.setAlpha(26);
		rg.setColorAt(0, c);
		c.setAlpha(0);
		rg.setColorAt(1, c);
		g.fillPath(path, rg);
	}
	g.setPen(QPen(theme::border, 1));
	g.drawPath(path);
	// brillo superior (sensación de profundidad)
	QLinearGradient hl(r.topLeft(), r.topRight());
	hl.setColorAt(0, QColor(255, 255, 255, 0));
	hl.setColorAt(0.5, QColor(255, 255, 255, 22));
	hl.setColorAt(1, QColor(255, 255, 255, 0));
	g.setPen(QPen(QBrush(hl), 1));
	g.drawLine(QPointF(r.left() + 14, r.top() + 0.5), QPointF(r.right() - 14, r.top() + 0.5));
}

// =================================================================== Badge
Badge::Badge(QWidget *p) : QWidget(p)
{
	setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}
void Badge::set(const QString &text, QColor c)
{
	if (t_ == text && c_ == c)
		return;
	t_ = text;
	c_ = c;
	updateGeometry();
	update();
}
void Badge::setStatus(Status s)
{
	set(QString::fromUtf8(status_label(s)), theme::state(s));
}
QSize Badge::sizeHint() const
{
	QFont f = font();
	f.setPixelSize(10);
	f.setBold(true);
	f.setLetterSpacing(QFont::AbsoluteSpacing, 0.8);
	return {QFontMetrics(f).horizontalAdvance(t_) + 22, 20};
}
void Badge::paintEvent(QPaintEvent *)
{
	if (t_.isEmpty())
		return;
	QPainter g(this);
	g.setRenderHint(QPainter::Antialiasing);
	QRectF r = QRectF(rect()).adjusted(0.5, 1.5, -0.5, -1.5);
	QColor bg = c_;
	bg.setAlpha(30);
	QColor br = c_;
	br.setAlpha(90);
	g.setPen(QPen(br, 1));
	g.setBrush(bg);
	g.drawRoundedRect(r, r.height() / 2, r.height() / 2);
	g.setBrush(c_);
	g.setPen(Qt::NoPen);
	g.drawEllipse(QPointF(r.left() + 8, r.center().y()), 2.6, 2.6);
	QFont f = font();
	f.setPixelSize(10);
	f.setBold(true);
	f.setLetterSpacing(QFont::AbsoluteSpacing, 0.8);
	g.setFont(f);
	g.setPen(c_);
	g.drawText(r.adjusted(14, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft, t_);
}

// =================================================================== SvgIcon
SvgIcon::SvgIcon(const QString &name, QColor c, int size, QWidget *p) : QWidget(p), n_(name), c_(c)
{
	setFixedSize(size, size);
}
void SvgIcon::set(const QString &name, QColor c)
{
	n_ = name;
	c_ = c;
	update();
}
void SvgIcon::setAngle(double deg)
{
	a_ = deg;
	update();
}
void SvgIcon::paintEvent(QPaintEvent *)
{
	QPainter g(this);
	g.setRenderHint(QPainter::Antialiasing);
	if (a_ != 0) {
		g.translate(width() / 2.0, height() / 2.0);
		g.rotate(a_);
		g.translate(-width() / 2.0, -height() / 2.0);
	}
	icons::paint(g, n_, c_, QRectF(rect()));
}

// =================================================================== Ring
Ring::Ring(QColor c, int size, QWidget *p) : QWidget(p), c_(c)
{
	setFixedSize(size, size);
	anim_.setDuration(450);
	anim_.setEasingCurve(QEasingCurve::OutCubic);
	QObject::connect(&anim_, &QVariantAnimation::valueChanged, this, [this](const QVariant &v) {
		shown_ = v.toDouble();
		update();
	});
}
void Ring::setValue(double frac, const QString &center)
{
	center_ = center;
	if (std::isnan(frac)) {
		v_ = NAN;
		anim_.stop();
		shown_ = 0;
		update();
		return;
	}
	frac = std::max(0.0, std::min(1.0, frac));
	if (!std::isnan(v_) && std::abs(frac - v_) < 1e-4) {
		update();
		return;
	}
	v_ = frac;
	anim_.stop();
	anim_.setStartValue(shown_);
	anim_.setEndValue(frac);
	anim_.start();
}
void Ring::paintEvent(QPaintEvent *)
{
	QPainter g(this);
	g.setRenderHint(QPainter::Antialiasing);
	const double w = std::max(5.0, width() * 0.085);
	QRectF r = QRectF(rect()).adjusted(w / 2 + 1, w / 2 + 1, -w / 2 - 1, -w / 2 - 1);
	g.setPen(QPen(theme::grid, w, Qt::SolidLine, Qt::RoundCap));
	g.drawArc(r, 225 * 16, -270 * 16);
	if (!std::isnan(v_) && shown_ > 0.002) {
		QConicalGradient cg(r.center(), 225);
		QColor a = c_;
		a.setAlpha(120);
		cg.setColorAt(0, c_);
		cg.setColorAt(0.75, a);
		cg.setColorAt(1, c_);
		g.setPen(QPen(QBrush(c_), w, Qt::SolidLine, Qt::RoundCap));
		g.drawArc(r, 225 * 16, -(int)(270 * 16 * shown_));
	}
	QFont f = font();
	f.setPixelSize(std::max(11, width() / 5));
	f.setBold(true);
	g.setFont(f);
	g.setPen(std::isnan(v_) ? theme::faint : theme::text);
	g.drawText(rect(), Qt::AlignCenter, std::isnan(v_) ? "—" : center_);
}

// =================================================================== TimeChart
TimeChart::TimeChart(const History *h, QWidget *p) : QWidget(p), h_(h)
{
	setMouseTracking(true);
	setMinimumHeight(48);
	scroll_.setDuration(500);
	scroll_.setEasingCurve(QEasingCurve::InOutSine);
	QObject::connect(&scroll_, &QVariantAnimation::valueChanged, this, [this](const QVariant &v) {
		shown_now_ = (uint64_t)v.toLongLong();
		update();
	});
}
void TimeChart::setSeries(const std::vector<Series> &s, const QString &unit, double fixed_min, double fixed_max)
{
	bool same = s.size() == series_.size() && unit == unit_ && fixed_min == fmin_ &&
		    (fixed_max == fmax_ || (std::isnan(fixed_max) && std::isnan(fmax_)));
	for (size_t i = 0; same && i < s.size(); i++)
		same = s[i].key == series_[i].key && s[i].name == series_[i].name && s[i].color == series_[i].color;
	if (same)
		return;
	series_ = s;
	unit_ = unit;
	fmin_ = fixed_min;
	fmax_ = fixed_max;
	data_.assign(series_.size(), {});
	if (now_)
		refresh(now_);
	update();
}
void TimeChart::setWindow(uint64_t ms)
{
	window_ = ms;
	if (now_)
		refresh(now_);
}
void TimeChart::setCompact(bool c)
{
	compact_ = c;
	setMinimumHeight(c ? 40 : 200);
	update();
}
void TimeChart::refresh(uint64_t now)
{
	now_ = now;
	if (!isVisible() && shown_now_)
		return; // oculto: no se piden datos (se piden al mostrarse en el siguiente ciclo)
	data_.resize(series_.size());
	for (size_t i = 0; i < series_.size(); i++)
		data_[i] = h_->range(series_[i].key, now > window_ + 3000 ? now - window_ - 3000 : 0);
	if (animated_ && shown_now_ && now > shown_now_ && now - shown_now_ < 5000) {
		scroll_.stop();
		scroll_.setStartValue((qlonglong)shown_now_);
		scroll_.setEndValue((qlonglong)now);
		scroll_.start();
	} else {
		shown_now_ = now;
		update();
	}
}
bool TimeChart::seriesHasData(size_t i) const
{
	if (i >= data_.size())
		return false;
	const uint64_t from = now_ > window_ ? now_ - window_ : 0;
	for (auto &p : data_[i])
		if (p.t_ms >= from && !std::isnan(p.v))
			return true;
	return false;
}
bool TimeChart::hasRealData() const
{
	for (size_t i = 0; i < data_.size(); i++)
		if (seriesHasData(i))
			return true;
	return false;
}
void TimeChart::mouseMoveEvent(QMouseEvent *e)
{
	if (compact_)
		return;
	hover_x_ = (int)e->position().x();
	update();
}
void TimeChart::leaveEvent(QEvent *)
{
	hover_x_ = -1;
	update();
}

static double nice_ceil(double v)
{
	if (v <= 0)
		return 1;
	const double e = std::pow(10, std::floor(std::log10(v)));
	for (double m : {1.0, 2.0, 2.5, 5.0, 10.0})
		if (v <= m * e)
			return m * e;
	return 10 * e;
}

void TimeChart::paintEvent(QPaintEvent *)
{
	QPainter g(this);
	g.setRenderHint(QPainter::Antialiasing);
	const uint64_t to = shown_now_ ? shown_now_ : now_, from = to > window_ ? to - window_ : 0;
	QFont small = font();
	small.setPixelSize(10);
	g.setFont(small);
	QRectF r = compact_ ? QRectF(rect()).adjusted(1, 4, -1, -2) : QRectF(rect()).adjusted(48, 22, -12, -22);

	// rango vertical
	double lo = fmin_, hi = fmax_;
	if (std::isnan(hi)) {
		double mx = NAN, mn = NAN;
		for (auto &d : data_)
			for (auto &p : d)
				if (!std::isnan(p.v) && p.t_ms >= from) {
					mx = std::isnan(mx) ? p.v : std::max(mx, p.v);
					mn = std::isnan(mn) ? p.v : std::min(mn, p.v);
				}
		hi = std::isnan(mx) ? 100 : nice_ceil(std::max(mx * 1.12, lo + 1));
		if (std::isnan(lo))
			lo = std::isnan(mn) ? 0 : std::floor(mn * 0.9);
	}
	if (std::isnan(lo))
		lo = 0;
	if (hi <= lo)
		hi = lo + 1;
	auto X = [&](uint64_t t) { return r.left() + (double)((int64_t)t - (int64_t)from) / (double)window_ * r.width(); };
	auto Y = [&](double v) { return r.bottom() - (std::max(lo, std::min(hi, v)) - lo) / (hi - lo) * r.height(); };

	// rejilla
	g.setPen(QPen(theme::grid, 1, compact_ ? Qt::DotLine : Qt::SolidLine));
	const int hl = compact_ ? 2 : 4;
	for (int i = 0; i <= hl; i++) {
		const double y = r.top() + r.height() * i / hl;
		if (compact_ && (i == 0 || i == hl))
			continue;
		g.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
		if (!compact_) {
			g.setPen(theme::faint);
			g.drawText(QRectF(0, y - 8, r.left() - 8, 16), Qt::AlignRight | Qt::AlignVCenter,
				   num(hi - (hi - lo) * i / hl, hi - lo < 10 ? 1 : 0));
			g.setPen(QPen(theme::grid, 1));
		}
	}
	if (!compact_) {
		g.setPen(theme::faint);
		g.drawText(QRectF(0, 0, r.left() - 8, 12), Qt::AlignRight | Qt::AlignTop, unit_);
		for (int i = 0; i <= 4; i++) {
			const double x = r.left() + r.width() * i / 4;
			const double secs = window_ / 1000.0 * (4 - i) / 4;
			QString lbl = i == 4 ? "ahora" : secs >= 60 ? "−" + num(secs / 60, secs < 600 && std::fmod(secs, 60) ? 1 : 0) + " min" : "−" + num(secs, 0) + " s";
			g.drawText(QRectF(x - 40, r.bottom() + 4, 80, 16), Qt::AlignHCenter | Qt::AlignTop, lbl);
		}
	}

	const bool dense = window_ > 5 * 60000; // ventanas largas: columnas mín./máx./media
	const uint64_t gap = 3500;               // > 3 muestras perdidas = hueco
	bool any = false;
	g.save();
	g.setClipRect(r.adjusted(-2, -2, 2, 2));
	for (size_t i = 0; i < series_.size() && i < data_.size(); i++) {
		const QColor c = series_[i].color;
		if (!dense) {
			for (auto &seg : History::segments(data_[i], gap)) {
				QPainterPath line, fill;
				bool first = true;
				for (auto &p : seg) {
					if (p.t_ms + 2000 < from)
						continue;
					QPointF pt(X(p.t_ms), Y(p.v));
					if (first) {
						line.moveTo(pt);
						fill.moveTo(pt.x(), r.bottom());
						fill.lineTo(pt);
						first = false;
					} else {
						line.lineTo(pt);
						fill.lineTo(pt);
					}
				}
				if (first)
					continue;
				any = true;
				fill.lineTo(line.currentPosition().x(), r.bottom());
				if (i == 0 || series_.size() <= 2) {
					QLinearGradient fg(0, r.top(), 0, r.bottom());
					QColor a = c;
					a.setAlpha(series_.size() <= 1 ? 70 : 36);
					fg.setColorAt(0, a);
					a.setAlpha(0);
					fg.setColorAt(1, a);
					g.fillPath(fill, fg);
				}
				g.setPen(QPen(c, compact_ ? 1.6 : 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
				g.setBrush(Qt::NoBrush);
				g.drawPath(line);
				if (seg.size() == 1) { // un único punto aislado
					g.setBrush(c);
					g.drawEllipse(line.currentPosition(), 2, 2);
				}
			}
		} else {
			const int cols = std::max(10, (int)(r.width() / 2));
			auto b = History::downsample(data_[i], from, to, cols);
			QPainterPath band, avg;
			std::vector<QPointF> upper, lower;
			auto flush = [&] {
				if (upper.empty())
					return;
				QPainterPath poly;
				poly.moveTo(upper.front());
				for (auto &p : upper)
					poly.lineTo(p);
				for (auto it = lower.rbegin(); it != lower.rend(); ++it)
					poly.lineTo(*it);
				poly.closeSubpath();
				QColor a = c;
				a.setAlpha(45);
				g.fillPath(poly, a);
				upper.clear();
				lower.clear();
			};
			bool pen_down = false;
			for (auto &k : b) {
				if (std::isnan(k.avg)) {
					flush();
					pen_down = false;
					continue;
				}
				any = true;
				const double x = X(k.t_ms);
				upper.push_back({x, Y(k.max)});
				lower.push_back({x, Y(k.min)});
				if (!pen_down)
					avg.moveTo(x, Y(k.avg));
				else
					avg.lineTo(x, Y(k.avg));
				pen_down = true;
			}
			flush();
			g.setPen(QPen(c, compact_ ? 1.4 : 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
			g.setBrush(Qt::NoBrush);
			g.drawPath(avg);
		}
	}
	g.restore();

	if (!any) {
		QFont f = font();
		f.setPixelSize(compact_ ? 10 : 12);
		g.setFont(f);
		QRectF tr = g.boundingRect(r.adjusted(20, 0, -20, 0), Qt::AlignCenter | Qt::TextWordWrap, empty_).adjusted(-10, -5, 10, 5);
		g.setPen(Qt::NoPen);
		g.setBrush(theme::panelBot);
		g.drawRoundedRect(tr, 6, 6);
		g.setPen(theme::faint);
		g.drawText(r.adjusted(20, 0, -20, 0), Qt::AlignCenter | Qt::TextWordWrap, empty_);
		return;
	}

	// lectura bajo el ratón
	if (!compact_ && hover_x_ >= r.left() && hover_x_ <= r.right()) {
		const uint64_t t = from + (uint64_t)((hover_x_ - r.left()) / r.width() * window_);
		g.setPen(QPen(QColor(255, 255, 255, 60), 1, Qt::DashLine));
		g.drawLine(QPointF(hover_x_, r.top()), QPointF(hover_x_, r.bottom()));
		QStringList lines;
		lines << clockText(t);
		const uint64_t tol = dense ? window_ / std::max(10.0, r.width() / 2) : 1500;
		for (size_t i = 0; i < series_.size() && i < data_.size(); i++) {
			const Point *best = nullptr;
			for (auto &p : data_[i]) {
				const uint64_t d = p.t_ms > t ? p.t_ms - t : t - p.t_ms;
				if (d <= tol && (!best || d < (best->t_ms > t ? best->t_ms - t : t - best->t_ms)))
					best = &p;
			}
			lines << series_[i].name + ": " +
					 (!best ? QString("sin muestra") : std::isnan(best->v) ? QString("sin lectura real") : num(best->v, 1) + " " + unit_);
		}
		QFont f = font();
		f.setPixelSize(11);
		g.setFont(f);
		QFontMetrics fm(f);
		int w = 0;
		for (auto &l : lines)
			w = std::max(w, fm.horizontalAdvance(l));
		QRectF box(hover_x_ + 10, r.top() + 6, w + 18, lines.size() * 16 + 10);
		if (box.right() > r.right())
			box.moveRight(hover_x_ - 10);
		g.setPen(QPen(theme::border, 1));
		g.setBrush(QColor(0x14, 0x18, 0x21, 235));
		g.drawRoundedRect(box, 8, 8);
		for (int k = 0; k < lines.size(); k++) {
			g.setPen(k == 0 ? theme::dim : (k - 1 < (int)series_.size() ? series_[k - 1].color : theme::text));
			g.drawText(QPointF(box.left() + 9, box.top() + 18 + k * 16), lines[k]);
		}
	}
}

// =================================================================== ChartPanel
static QPushButton *segButton(const QString &t, QWidget *p)
{
	auto *b = new QPushButton(t, p);
	b->setObjectName("seg");
	b->setCheckable(true);
	b->setCursor(Qt::PointingHandCursor);
	return b;
}

ChartPanel::ChartPanel(const History *h, const QString &title, QWidget *p) : Panel(p, theme::accent), h_(h)
{
	auto *v = new QVBoxLayout(this);
	v->setContentsMargins(18, 14, 18, 14);
	v->setSpacing(10);
	auto *topw = new QWidget(this);
	auto *top = new FlowLayout(topw, 8, 6);
	auto *tw = new QWidget(topw);
	auto *th = new QHBoxLayout(tw);
	th->setContentsMargins(0, 4, 12, 0);
	th->addWidget(new SvgIcon("chart", theme::accent, 20, tw));
	auto *t = new QLabel(title.toUpper(), tw);
	t->setObjectName("cardTitle");
	th->addWidget(t);
	top->addWidget(tw);
	winGroup_ = new QButtonGroup(this);
	const std::pair<const char *, uint64_t> W[] = {{"1 min", 60000}, {"5 min", 300000}, {"15 min", 900000}, {"1 h", 3600000}};
	for (auto &w : W) {
		auto *b = segButton(w.first, this);
		b->setProperty("ms", (qulonglong)w.second);
		winGroup_->addButton(b);
		top->addWidget(b);
		if (w.second == 60000)
			b->setChecked(true);
	}
	QObject::connect(winGroup_, &QButtonGroup::buttonClicked, this, [this](QAbstractButton *b) { setWindow(b->property("ms").toULongLong()); });
	v->addWidget(topw);
	catBar_ = new QWidget(this);
	new FlowLayout(catBar_, 6, 6);
	catGroup_ = new QButtonGroup(this);
	v->addWidget(catBar_);
	chart_ = new TimeChart(h, this);
	chart_->setCompact(false);
	chart_->setAnimated(true);
	chart_->setMinimumHeight(250);
	v->addWidget(chart_, 1);
	legend_ = new QWidget(this);
	new FlowLayout(legend_, 16, 4);
	v->addWidget(legend_);
	note_ = new QLabel(this);
	note_->setObjectName("faint");
	note_->setWordWrap(true);
	v->addWidget(note_);
}

void ChartPanel::addCategory(const Category &c)
{
	cats_.push_back(c);
	auto *b = segButton(c.name, catBar_);
	if (!c.icon.isEmpty())
		b->setIcon(icons::icon(c.icon, theme::dim, theme::accent, 16));
	const int idx = (int)cats_.size() - 1;
	catGroup_->addButton(b, idx);
	catBar_->layout()->addWidget(b);
	QObject::connect(b, &QPushButton::clicked, this, [this, idx] { select(idx); });
	if (cats_.size() == 1) {
		b->setChecked(true);
		select(0);
	}
}

void ChartPanel::select(int i)
{
	if (i < 0 || i >= (int)cats_.size())
		return;
	cur_ = i;
	if (auto *b = catGroup_->button(i))
		b->setChecked(true);
	rebuildSeries();
}

void ChartPanel::rebuildSeries()
{
	if (cats_.empty())
		return;
	auto &c = cats_[cur_];
	auto s = c.series ? c.series() : std::vector<Series>{};
	// solo si cambian las claves (evita reiniciar la animación cada segundo)
	bool same = s.size() == chart_->series().size();
	for (size_t i = 0; same && i < s.size(); i++)
		same = s[i].key == chart_->series()[i].key && s[i].name == chart_->series()[i].name;
	if (!same)
		chart_->setSeries(s, c.unit, 0, c.fixed_max);
	chart_->setEmptyText(c.enabled ? "Sin lecturas reales de esta magnitud en la ventana elegida" : c.note);
	note_->setText(c.note);
}

void ChartPanel::setWindow(uint64_t ms)
{
	chart_->setWindow(ms);
	for (auto *b : winGroup_->buttons())
		b->setChecked(b->property("ms").toULongLong() == ms);
}

void ChartPanel::refresh(uint64_t now)
{
	rebuildSeries();
	chart_->refresh(now);
	updateLegend(now);
}

void ChartPanel::updateLegend(uint64_t)
{
	auto *l = legend_->layout();
	const auto &s = chart_->series();
	// reconstruye las etiquetas solo si cambió el número de series
	while (l->count() > (int)s.size()) {
		auto *it = l->takeAt(l->count() - 1);
		delete it->widget();
		delete it;
	}
	while (l->count() < (int)s.size()) {
		auto *lab = new QLabel(legend_);
		lab->setTextFormat(Qt::RichText);
		l->addWidget(lab);
	}
	for (size_t i = 0; i < s.size(); i++) {
		auto *lab = static_cast<QLabel *>(l->itemAt((int)i)->widget());
		const Point last = h_->last(s[i].key);
		QString val = !chart_->seriesHasData(i) ? "<span style='color:#7c869b'>sin lecturas reales</span>"
			      : std::isnan(last.v) ? "<span style='color:#7c869b'>última muestra sin lectura</span>"
						  : "<b>" + num(last.v, last.v < 100 ? 1 : 0) + " " + cats_[cur_].unit + "</b>";
		lab->setText(QString("<span style='color:%1'>●</span> <span style='color:#8b93a7'>%2</span> %3")
				     .arg(s[i].color.name(), s[i].name.toHtmlEscaped(), val));
	}
}

// =================================================================== SensorCard
SensorCard::SensorCard(const QString &icon, const QString &title, QColor accent, const History *h, QWidget *p)
	: Panel(p, accent), accent_(accent)
{
	setMinimumHeight(230);
	auto *v = new QVBoxLayout(this);
	v->setContentsMargins(16, 14, 16, 12);
	v->setSpacing(6);
	auto *top = new QHBoxLayout;
	top->setSpacing(8);
	top->addWidget(new SvgIcon(icon, accent, 20, this));
	auto *t = new QLabel(title.toUpper(), this);
	t->setObjectName("cardTitle");
	top->addWidget(t);
	top->addStretch();
	badge_ = new Badge(this);
	top->addWidget(badge_);
	v->addLayout(top);

	auto *mid = new QHBoxLayout;
	auto *left = new QVBoxLayout;
	left->setSpacing(2);
	auto *bv = new QHBoxLayout;
	bv->setSpacing(6);
	big_ = new QLabel("—", this);
	big_->setObjectName("big");
	unit_ = new QLabel(this);
	unit_->setObjectName("unit");
	bv->addWidget(big_, 0, Qt::AlignBottom);
	bv->addWidget(unit_, 0, Qt::AlignBottom);
	bv->addStretch();
	left->addLayout(bv);
	rows_ = new QGridLayout;
	rows_->setHorizontalSpacing(14);
	rows_->setVerticalSpacing(2);
	rows_->setColumnStretch(2, 1);
	left->addLayout(rows_);
	mid->addLayout(left, 1);
	ring_ = new Ring(accent, 78, this);
	mid->addWidget(ring_, 0, Qt::AlignTop);
	v->addLayout(mid);
	chart_ = new TimeChart(h, this);
	chart_->setCompact(true);
	chart_->setFixedHeight(54);
	v->addWidget(chart_);
	footer_ = new QLabel(this);
	footer_->setObjectName("faint");
	footer_->setWordWrap(true);
	footer_->setTextFormat(Qt::RichText);
	footer_->hide();
	v->addWidget(footer_);

	tween_.setDuration(380);
	tween_.setEasingCurve(QEasingCurve::OutCubic);
	QObject::connect(&tween_, &QVariantAnimation::valueChanged, this, [this](const QVariant &x) {
		shown_ = x.toDouble();
		big_->setText(num(shown_, dec_));
	});
}

void SensorCard::setMain(const Reading &in, int dec, uint64_t now, const QString &unit_override)
{
	const Reading r = effective(in, now);
	badge_->setStatus(r.status);
	big_->setToolTip(tip(in, now));
	if (r.status != Status::Real) {
		tween_.stop();
		shown_ = NAN;
		big_->setText(QString::fromUtf8(status_label(r.status)));
		big_->setStyleSheet(QString("font-size:18px; color:%1;").arg(theme::state(r.status).name()));
		unit_->clear();
		return;
	}
	big_->setStyleSheet({});
	unit_->setText(unit_override.isEmpty() ? qs(r.unit) : unit_override);
	dec_ = dec;
	if (std::isnan(shown_)) {
		shown_ = r.value;
		big_->setText(num(r.value, dec));
	} else if (std::abs(shown_ - r.value) > 1e-9) {
		tween_.stop();
		tween_.setStartValue(shown_);
		tween_.setEndValue(r.value);
		tween_.start();
	}
}

void SensorCard::setMainText(const QString &big, const QString &unit, Status st, const QString &tooltip)
{
	tween_.stop();
	shown_ = NAN;
	badge_->setStatus(st);
	big_->setText(big);
	big_->setStyleSheet(st == Status::Real ? QString() : QString("font-size:18px; color:%1;").arg(theme::state(st).name()));
	unit_->setText(unit);
	big_->setToolTip(tooltip);
}

void SensorCard::setRing(double frac, const QString &center)
{
	ring_->show();
	ring_->setValue(frac, center);
}
void SensorCard::hideRing() { ring_->hide(); }

void SensorCard::setRows(const QList<Row> &rows)
{
	while (rowW_.size() < rows.size()) {
		auto *a = new QLabel(this), *b = new QLabel(this);
		a->setObjectName("rowLabel");
		b->setObjectName("rowValue");
		rows_->addWidget(a, rowW_.size(), 0);
		rows_->addWidget(b, rowW_.size(), 1);
		rowW_.append(qMakePair(a, b));
	}
	for (int i = 0; i < rowW_.size(); i++) {
		const bool on = i < rows.size();
		rowW_[i].first->setVisible(on);
		rowW_[i].second->setVisible(on);
		if (!on)
			continue;
		rowW_[i].first->setText(rows[i].label);
		rowW_[i].second->setText(rows[i].value);
		rowW_[i].second->setStyleSheet(rows[i].st == Status::Real ? QString() : QString("color:%1;").arg(theme::state(rows[i].st).name()));
		rowW_[i].first->setToolTip(rows[i].tip);
		rowW_[i].second->setToolTip(rows[i].tip);
	}
}

void SensorCard::setFooter(const QString &html)
{
	footer_->setVisible(!html.isEmpty());
	footer_->setText(html);
}

// =================================================================== FlowLayout
FlowLayout::FlowLayout(QWidget *p, int hspace, int vspace) : QLayout(p), hs_(hspace), vs_(vspace)
{
	setContentsMargins(0, 0, 0, 0);
}
FlowLayout::~FlowLayout()
{
	while (QLayoutItem *it = takeAt(0))
		delete it;
}
QSize FlowLayout::minimumSize() const
{
	QSize s;
	for (auto *it : items_)
		s = s.expandedTo(it->minimumSize());
	const QMargins m = contentsMargins();
	return s + QSize(m.left() + m.right(), m.top() + m.bottom());
}
int FlowLayout::arrange(const QRect &rect, bool test) const
{
	const QMargins m = contentsMargins();
	const QRect r = rect.adjusted(m.left(), m.top(), -m.right(), -m.bottom());
	int x = r.x(), y = r.y(), line = 0;
	for (auto *it : items_) {
		if (it->widget() && !it->widget()->isVisibleTo(parentWidget()))
			continue;
		const QSize sh = it->sizeHint();
		if (x + sh.width() > r.right() + 1 && line > 0) {
			x = r.x();
			y += line + vs_;
			line = 0;
		}
		if (!test)
			it->setGeometry(QRect(QPoint(x, y), sh));
		x += sh.width() + hs_;
		line = std::max(line, sh.height());
	}
	return y + line - rect.y() + m.bottom();
}

// =================================================================== CardGrid
CardGrid::CardGrid(int min_col_width, QWidget *p, int max_cols) : QWidget(p), minw_(min_col_width), maxc_(max_cols)
{
	g_ = new QGridLayout(this);
	g_->setContentsMargins(0, 0, 0, 0);
	g_->setSpacing(14);
}
void CardGrid::add(QWidget *w, int span)
{
	w->setParent(this);
	items_.append({w, span});
	relayout(std::max(1, cols_));
}
void CardGrid::resizeEvent(QResizeEvent *e)
{
	QWidget::resizeEvent(e);
	const int cols = std::max(1, std::min(maxc_, (e->size().width() + 14) / (minw_ + 14)));
	if (cols != cols_)
		relayout(cols);
}
void CardGrid::relayout(int cols)
{
	cols_ = cols;
	while (g_->count())
		delete g_->takeAt(0);
	for (int c = 0; c < 4; c++)
		g_->setColumnStretch(c, c < cols ? 1 : 0);
	int row = 0, col = 0;
	for (auto &it : items_) {
		const int span = std::min(it.span, cols);
		if (col + span > cols) {
			row++;
			col = 0;
		}
		g_->addWidget(it.w, row, col, 1, span);
		col += span;
		if (col >= cols) {
			row++;
			col = 0;
		}
	}
}

// =================================================================== FanTile
class FracBar : public QWidget {
public:
	FracBar(QColor c, QWidget *p) : QWidget(p), c_(c) { setFixedHeight(8); }
	void set(double f)
	{
		f_ = f;
		update();
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter g(this);
		g.setRenderHint(QPainter::Antialiasing);
		QRectF r = QRectF(rect()).adjusted(0, 1, 0, -1);
		g.setPen(Qt::NoPen);
		g.setBrush(theme::grid);
		g.drawRoundedRect(r, 3, 3);
		if (std::isnan(f_))
			return;
		QRectF v = r;
		v.setWidth(r.width() * std::max(0.0, std::min(1.0, f_)));
		QLinearGradient lg(v.topLeft(), v.topRight());
		QColor a = c_;
		a.setAlpha(140);
		lg.setColorAt(0, a);
		lg.setColorAt(1, c_);
		g.setBrush(lg);
		g.drawRoundedRect(v, 3, 3);
	}

private:
	QColor c_;
	double f_ = NAN;
};

FanTile::FanTile(const History *h, QWidget *p) : Panel(p, theme::fan)
{
	setMinimumHeight(220);
	auto *v = new QVBoxLayout(this);
	v->setContentsMargins(16, 14, 16, 12);
	v->setSpacing(8);
	auto *top = new QHBoxLayout;
	icon_ = new SvgIcon("fan", theme::fan, 44, this);
	top->addWidget(icon_);
	auto *nv = new QVBoxLayout;
	nv->setSpacing(0);
	name_ = new QLabel(this);
	name_->setStyleSheet("font-size:15px; font-weight:600; background:transparent;");
	dev_ = new QLabel(this);
	dev_->setObjectName("dim");
	nv->addWidget(name_);
	nv->addWidget(dev_);
	top->addLayout(nv, 1);
	auto *rv = new QVBoxLayout;
	rv->setSpacing(0);
	rpm_ = new QLabel(this);
	rpm_->setObjectName("big");
	rpm_->setAlignment(Qt::AlignRight);
	pct_ = new QLabel(this);
	pct_->setObjectName("dim");
	pct_->setAlignment(Qt::AlignRight);
	rv->addWidget(rpm_);
	rv->addWidget(pct_);
	top->addLayout(rv);
	v->addLayout(top);
	auto *bar = new FracBar(theme::fan, this);
	bar_ = bar;
	v->addWidget(bar);
	auto *b = new QHBoxLayout;
	b->setSpacing(6);
	auto *l1 = new QLabel("LECTURA", this);
	l1->setObjectName("faint");
	read_ = new Badge(this);
	auto *l2 = new QLabel("CONTROL", this);
	l2->setObjectName("faint");
	ctrl_ = new Badge(this);
	b->addWidget(l1);
	b->addWidget(read_);
	b->addSpacing(10);
	b->addWidget(l2);
	b->addWidget(ctrl_);
	b->addStretch();
	v->addLayout(b);
	src_ = new QLabel(this);
	src_->setObjectName("faint");
	src_->setWordWrap(true);
	v->addWidget(src_);
	chart_ = new TimeChart(h, this);
	chart_->setCompact(true);
	chart_->setFixedHeight(50);
	v->addWidget(chart_);

	spin_ = new QTimer(this);
	spin_->setInterval(40);
	QObject::connect(spin_, &QTimer::timeout, this, [this] {
		if (std::isnan(rpm_v_) || rpm_v_ <= 0)
			return;
		// giro solo ilustrativo: proporcional a las RPM reales, a escala para que se vea
		angle_ = std::fmod(angle_ + rpm_v_ / 60.0 * 360.0 * 0.04 * 0.12, 360.0);
		icon_->setAngle(angle_);
	});
}

void FanTile::showEvent(QShowEvent *)
{
	if (!std::isnan(rpm_v_))
		spin_->start();
}
void FanTile::hideEvent(QHideEvent *) { spin_->stop(); }

void FanTile::set(const FanInfo &f, const QString &device_name, uint64_t now)
{
	const Reading rpm = effective(f.rpm, now), pct = effective(f.pct, now);
	name_->setText(qs(f.name));
	dev_->setText(device_name);
	rpm_->setText(rpm.ok() ? num(rpm.value, 0) : QString::fromUtf8(status_label(rpm.status)));
	rpm_->setStyleSheet(rpm.ok() ? QString() : QString("font-size:16px; color:%1;").arg(theme::state(rpm.status).name()));
	rpm_->setToolTip(tip(f.rpm, now));
	pct_->setText(rpm.ok() ? "RPM · " + (pct.ok() ? num(pct.value, 0) + " % de velocidad" : QString("porcentaje ") + status_label(pct.status))
			       : (pct.ok() ? num(pct.value, 0) + " % de velocidad" : QString()));
	pct_->setToolTip(tip(f.pct, now));
	static_cast<FracBar *>(bar_)->set(pct.ok() ? pct.value / 100.0 : NAN);
	// LECTURA: REAL si hay RPM o porcentaje reales
	const Status rs = rpm.ok() || pct.ok() ? Status::Real : rpm.status;
	read_->set(rs == Status::Real ? "LECTURA REAL" : QString::fromUtf8(status_label(rs)), theme::state(rs));
	switch (f.control) {
	case Support::Supported: ctrl_->set("CONTROL DISPONIBLE", theme::accent); break;
	case Support::Unsupported: ctrl_->set("NO SOPORTADO", theme::sUnsupported); break;
	default: ctrl_->set("NO HABILITADO", theme::sUnavail); break;
	}
	ctrl_->setToolTip(qs(f.control_note));
	src_->setText(QString("Fuente: %1 · calidad %2 · %3 · %4")
			      .arg(qs(f.rpm.source), QString::fromUtf8(quality_name(f.rpm.quality)), clockText(f.rpm.t_ms), qs(f.control_note)));
	const bool spinning = rpm.ok() && rpm.value > 0;
	rpm_v_ = spinning ? rpm.value : NAN;
	icon_->set("fan", spinning ? theme::fan : theme::faint);
	if (spinning && isVisible() && !spin_->isActive())
		spin_->start();
	if (!spinning)
		spin_->stop();
	const std::string k = key_fan(f, "rpm");
	if (k != key_) {
		key_ = k;
		chart_->setSeries({{k, "RPM", theme::fan}}, "RPM");
		chart_->setWindow(300000);
	}
	chart_->refresh(now);
}

InfoTile::InfoTile(const QString &icon, const QString &title, QWidget *p) : Panel(p)
{
	setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
	auto *v = new QVBoxLayout(this);
	v->setContentsMargins(16, 14, 16, 14);
	v->setSpacing(8);
	auto *top = new QHBoxLayout;
	top->addWidget(new SvgIcon(icon, theme::faint, 22, this));
	auto *t = new QLabel(title, this);
	t->setStyleSheet("font-size:14px; font-weight:600; background:transparent;");
	top->addWidget(t, 1);
	badge_ = new Badge(this);
	top->addWidget(badge_);
	v->addLayout(top);
	text_ = new QLabel(this);
	text_->setObjectName("dim");
	text_->setWordWrap(true);
	v->addWidget(text_);
}
void InfoTile::set(Status st, const QString &text, const QString &badge_text)
{
	if (badge_text.isEmpty())
		badge_->setStatus(st);
	else
		badge_->set(badge_text, theme::state(st));
	text_->setText(text);
}

// =================================================================== DiskList
QString diskIcon(const DiskInfo &d)
{
	if (d.kind == "NVMe")
		return "nvme";
	if (d.kind == "HDD")
		return "hdd";
	return "ssd";
}

DiskList::DiskList(QWidget *p) : QWidget(p)
{
	v_ = new QVBoxLayout(this);
	v_->setContentsMargins(0, 0, 0, 0);
	v_->setSpacing(8);
}

void DiskList::set(const std::vector<DiskInfo> &disks, uint64_t now)
{
	while (rows_.size() > (int)disks.size())
		delete rows_.takeLast().row;
	while (rows_.size() < (int)disks.size()) {
		auto *row = new QWidget(this);
		row->setAttribute(Qt::WA_StyledBackground, true);
		row->setStyleSheet("background:#0f1218; border:1px solid #1d222d; border-radius:10px;");
		auto *h = new QHBoxLayout(row);
		h->setContentsMargins(10, 8, 10, 8);
		auto *ic = new SvgIcon("ssd", theme::disk, 26, row);
		ic->setStyleSheet("background:transparent; border:none;");
		h->addWidget(ic);
		auto *tv = new QVBoxLayout;
		tv->setSpacing(0);
		auto *a = new QLabel(row), *b = new QLabel(row);
		a->setObjectName("model");
		b->setObjectName("info");
		a->setStyleSheet("background:transparent; border:none; font-weight:600;");
		b->setStyleSheet("background:transparent; border:none; color:#8b93a7; font-size:11px;");
		tv->addWidget(a);
		tv->addWidget(b);
		h->addLayout(tv, 1);
		auto *t = new QLabel(row);
		t->setObjectName("temp");
		t->setStyleSheet("background:transparent; border:none; font-size:18px; font-weight:600;");
		h->addWidget(t);
		auto *hb = new Badge(row);
		h->addWidget(hb);
		v_->addWidget(row);
		rows_.append({row, ic, a, b, t, hb});
	}
	for (int i = 0; i < rows_.size(); i++) {
		auto &d = disks[i];
		auto &rw = rows_[i];
		rw.ic->set(diskIcon(d), theme::disk);
		rw.model->setText(qs(d.model));
		rw.info->setText(QString("%1 · %2 GB · bus %3%4")
								  .arg(qs(d.kind))
								  .arg(d.size_gb)
								  .arg(qs(d.bus), d.letters.empty() ? QString() : " · " + qs(d.letters)));
		const Reading t = effective(d.temp, now);
		auto *tl = rw.temp;
		QString col = theme::text.name();
		if (t.ok()) {
			const double warn = d.temp_warning.ok() ? d.temp_warning.value : NAN;
			col = !std::isnan(warn) && t.value >= warn ? theme::sError.name()
			      : !std::isnan(warn) && t.value >= warn - 15 ? theme::sStale.name()
									  : theme::text.name();
			tl->setText(num(t.value, 0) + " °C");
			tl->setStyleSheet(QString("background:transparent; border:none; font-size:18px; font-weight:600; color:%1;").arg(col));
		} else {
			tl->setText(QString::fromUtf8(status_label(t.status)));
			tl->setStyleSheet(QString("background:transparent; border:none; font-size:11px; font-weight:600; color:%1;").arg(theme::state(t.status).name()));
		}
		tl->setToolTip(tip(d.temp, now) + (d.temp_warning.ok() ? "\nAviso del fabricante: " + num(d.temp_warning.value, 0) + " °C" : QString()) +
			       (d.temp_critical.ok() ? "\nCrítica del fabricante: " + num(d.temp_critical.value, 0) + " °C" : QString()));
		auto *hb = rw.health;
		const Reading h = effective(d.health, now);
		if (h.ok())
			hb->set("SALUD " + qs(d.health_text).toUpper(), h.value == 0 ? theme::sReal : h.value == 1 ? theme::sStale : theme::sError);
		else
			hb->set(QString("SALUD ") + status_label(h.status), theme::state(h.status));
		hb->setToolTip(tip(d.health, now) + "\n\nSMART completo: " + qs(d.smart_detail.note));
	}
}

} // namespace ui
