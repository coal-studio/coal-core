/* A layout that puts fixed-size cards left to right and wraps to the next row, packed tight with no
   gaps from leftover space (App Store, Overlays). */
#pragma once

#include <QLayout>
#include <QList>
#include <QStyle>
#include <QWidget>

class CoalFlowLayout : public QLayout {
public:
	explicit CoalFlowLayout(QWidget *parent = nullptr, int spacing = 12) : QLayout(parent), gap(spacing)
	{
		setContentsMargins(0, 0, 0, 0);
	}
	~CoalFlowLayout() override
	{
		while (QLayoutItem *it = takeAt(0))
			delete it;
	}

	void addItem(QLayoutItem *item) override { items.append(item); }
	int count() const override { return items.size(); }
	QLayoutItem *itemAt(int i) const override { return items.value(i); }
	QLayoutItem *takeAt(int i) override { return i >= 0 && i < items.size() ? items.takeAt(i) : nullptr; }
	Qt::Orientations expandingDirections() const override { return {}; }
	bool hasHeightForWidth() const override { return true; }
	int heightForWidth(int w) const override { return Arrange(QRect(0, 0, w, 0), false); }
	void setGeometry(const QRect &r) override
	{
		QLayout::setGeometry(r);
		Arrange(r, true);
	}
	QSize sizeHint() const override { return minimumSize(); }
	QSize minimumSize() const override
	{
		QSize s;
		for (QLayoutItem *it : items)
			s = s.expandedTo(it->minimumSize());
		const QMargins m = contentsMargins();
		return s + QSize(m.left() + m.right(), m.top() + m.bottom());
	}

	/* Removes and deletes every card. */
	void Clear()
	{
		while (QLayoutItem *it = takeAt(0)) {
			if (it->widget())
				it->widget()->deleteLater();
			delete it;
		}
	}

private:
	int Arrange(const QRect &rect, bool apply) const
	{
		const QMargins m = contentsMargins();
		const QRect r = rect.adjusted(m.left(), m.top(), -m.right(), -m.bottom());
		int x = r.x(), y = r.y(), rowH = 0;
		for (QLayoutItem *it : items) {
			if (it->widget() && it->widget()->isHidden())
				continue;
			const QSize s = it->sizeHint();
			if (x > r.x() && x + s.width() > r.right() + 1) {
				x = r.x();
				y += rowH + gap;
				rowH = 0;
			}
			if (apply)
				it->setGeometry(QRect(QPoint(x, y), s));
			x += s.width() + gap;
			rowH = qMax(rowH, s.height());
		}
		return y + rowH - rect.y() + m.bottom();
	}

	QList<QLayoutItem *> items;
	int gap;
};
