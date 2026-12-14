/* Small building blocks for the settings panels of Coal's official apps (App Store > app > Settings).
   Every control saves straight away (CoalApps debounces the upload to CoalStudio.gg). */
#pragma once

#include <utility/CoalApps.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QLabel>
#include <QSlider>
#include <QSpinBox>
#include <QVBoxLayout>
#include <QWidget>
#include <functional>

namespace CoalAppUi {

/* Edits one app's settings object and pushes every change to the module and to CoalStudio.gg. */
struct Binder {
	QString slug;
	std::function<QJsonObject()> get;
	std::function<void(const QJsonObject &)> apply; // module applies it live

	void Set(const QString &key, const QJsonValue &v) const
	{
		QJsonObject s = get();
		if (s.value(key) == v)
			return;
		s[key] = v;
		apply(s);
		CoalApps::Get()->SaveSettings(slug, s);
	}
};

inline QLabel *Field(const QString &text, QWidget *parent)
{
	auto *l = new QLabel(text, parent);
	l->setObjectName(QStringLiteral("asField"));
	return l;
}

inline QLabel *Note(const QString &text, QWidget *parent)
{
	auto *l = new QLabel(text, parent);
	l->setObjectName(QStringLiteral("asNote"));
	l->setWordWrap(true);
	return l;
}

inline QCheckBox *Check(const Binder &b, const QString &key, bool def, const QString &text, QWidget *parent)
{
	auto *c = new QCheckBox(text, parent);
	c->setChecked(b.get().value(key).toBool(def));
	c->setCursor(Qt::PointingHandCursor);
	QObject::connect(c, &QCheckBox::toggled, c, [b, key](bool on) { b.Set(key, on); });
	return c;
}

/* A slider with its value shown next to it. fmt formats the value ("%1%"). */
inline QWidget *Slider(const Binder &b, const QString &key, int def, int lo, int hi, const QString &fmt, QWidget *parent)
{
	auto *w = new QWidget(parent);
	auto *h = new QHBoxLayout(w);
	h->setContentsMargins(0, 0, 0, 0);
	auto *s = new QSlider(Qt::Horizontal, w);
	s->setRange(lo, hi);
	s->setValue(b.get().value(key).toInt(def));
	auto *v = new QLabel(fmt.arg(s->value()), w);
	v->setMinimumWidth(52);
	v->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
	h->addWidget(s, 1);
	h->addWidget(v);
	QObject::connect(s, &QSlider::valueChanged, w, [b, key, v, fmt](int x) {
		v->setText(fmt.arg(x));
		b.Set(key, x);
	});
	return w;
}

inline QComboBox *Choice(const Binder &b, const QString &key, const QString &def, const QList<QPair<QString, QString>> &items, QWidget *parent)
{
	auto *c = new QComboBox(parent);
	for (const auto &it : items)
		c->addItem(it.second, it.first);
	const int i = c->findData(b.get().value(key).toString(def));
	c->setCurrentIndex(i < 0 ? 0 : i);
	QObject::connect(c, &QComboBox::currentIndexChanged, c, [b, key, c](int) { b.Set(key, c->currentData().toString()); });
	return c;
}

inline QFormLayout *Form(QWidget *w)
{
	auto *f = new QFormLayout(w);
	f->setContentsMargins(0, 0, 0, 0);
	f->setHorizontalSpacing(14);
	f->setVerticalSpacing(10);
	f->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
	f->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	return f;
}

} // namespace CoalAppUi
