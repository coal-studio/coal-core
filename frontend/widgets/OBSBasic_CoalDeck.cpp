/* Coal: the Editor's scene list as cards.
 *
 * OBS's scene list (SceneTree) keeps doing all the work (switching, drag to reorder, rename, right-click menu).
 * Coal only draws each scene as a card: a still snapshot, the name, ON AIR on the scene that's live,
 * and its number key. Pressing 1-9 in the main window switches to that scene.
 */

#include "OBSBasic.hpp"

#include <OBSApp.hpp>
#include <components/SceneTree.hpp>
#include <utility/ThumbnailManager.hpp>
#include <utility/ThumbnailView.hpp>

#include <obs-frontend-api.h>

#include <QHash>
#include <QSet>
#include <QPainter>
#include <QPointer>
#include <QShortcut>
#include <QStyledItemDelegate>
#include <QTimer>

#include <algorithm>
#include <map>
#include <vector>

namespace {

QFont CardFont(int px, int weight)
{
	QFont f(QStringLiteral("CoalBody"));
	f.setPixelSize(px);
	f.setWeight(QFont::Weight(weight));
	return f;
}

class SceneCardDelegate : public QStyledItemDelegate {
public:
	SceneCardDelegate(SceneTree *tree) : QStyledItemDelegate(tree), tree(tree) {}

	QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override { return QSize(240, 64); }

	void paint(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &idx) const override
	{
		QListWidgetItem *item = tree->item(idx.row());
		if (!item)
			return;
		OBSScene scene = GetOBSRef<OBSScene>(item);
		obs_source_t *source = scene ? obs_scene_get_source(scene) : nullptr;

		OBSSourceAutoRelease live = obs_frontend_get_current_scene();
		const bool onAir = source && live.Get() == source;
		const bool selected = opt.state & QStyle::State_Selected;
		const bool hover = opt.state & QStyle::State_MouseOver;

		p->save();
		p->setRenderHint(QPainter::Antialiasing);
		p->setRenderHint(QPainter::SmoothPixmapTransform);
		const QRectF r = QRectF(opt.rect).adjusted(3.5, 3.5, -3.5, -3.5);
		p->fillRect(r, onAir ? QColor("#2A170C") : hover ? QColor("#261E19") : QColor("#1F1814"));
		const bool strong = onAir || selected;
		p->setPen(QPen(strong ? QColor("#F2600F") : hover ? QColor("#4A3B30") : QColor("#2C231D"), strong ? 2 : 1));
		p->drawRect(strong ? r.adjusted(0.5, 0.5, -0.5, -0.5) : r);

		// Mini live thumbnail, 16:9
		const qreal th = r.height() - 10;
		const QRectF thumb(r.left() + 5, r.top() + 5, th * 16.0 / 9.0, th);
		p->fillRect(thumb, QColor("#0E0B09"));
		if (source) {
			const QPixmap pm = Thumb(source);
			if (!pm.isNull()) {
				const QSizeF ps = pm.deviceIndependentSize();
				const qreal scale = std::max(thumb.width() / ps.width(), thumb.height() / ps.height());
				const QSizeF drawn = ps * scale;
				p->save();
				p->setClipRect(thumb);
				p->drawPixmap(QRectF(thumb.center().x() - drawn.width() / 2, thumb.center().y() - drawn.height() / 2,
						     drawn.width(), drawn.height()),
					      pm, QRectF(QPointF(0, 0), pm.size()));
				p->restore();
			}
		}
		p->setPen(QColor(0x3A, 0x2F, 0x26));
		p->setBrush(Qt::NoBrush);
		p->drawRect(thumb);

		// Number key (1-9 switch scenes)
		const int row = idx.row();
		qreal right = r.right() - 8;
		if (row < 9) {
			const QString key = QString::number(row + 1);
			p->setFont(CardFont(11, QFont::Bold));
			const QRectF kr(right - 16, r.center().y() - 8, 16, 16);
			p->setPen(onAir ? QColor("#F2600F") : QColor("#3A2F26"));
			p->drawRect(kr);
			p->setPen(onAir ? QColor("#FF7A2E") : QColor("#6E655E"));
			p->drawText(kr, Qt::AlignCenter, key);
			right = kr.left() - 8;
		}

		// Name, then ON AIR or a hint
		const qreal tx = thumb.right() + 10;
		const QFont nameFont = CardFont(14, QFont::Bold);
		p->setFont(nameFont);
		p->setPen(onAir || selected ? QColor("#F4EEE9") : QColor("#D9D0C9"));
		const QFontMetrics fm(nameFont);
		p->drawText(QRectF(tx, r.top() + 9, right - tx, 18), Qt::AlignLeft | Qt::AlignVCenter,
			    fm.elidedText(item->text(), Qt::ElideRight, int(right - tx)));
		if (onAir) {
			const QFont bf = CardFont(9, QFont::Bold);
			p->setFont(bf);
			const QRectF br(tx, r.top() + 31, 48, 14);
			p->fillRect(br, QColor("#F2600F"));
			p->setBrush(Qt::white);
			p->setPen(Qt::NoPen);
			p->drawEllipse(QPointF(br.left() + 7, br.center().y()), 2.4, 2.4);
			p->setPen(Qt::white);
			p->drawText(br.adjusted(12, 0, 0, 0), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("ON AIR"));
		} else {
			p->setFont(CardFont(11, QFont::DemiBold));
			p->setPen(QColor("#6E655E"));
			p->drawText(QRectF(tx, r.top() + 29, right - tx, 16), Qt::AlignLeft | Qt::AlignVCenter,
				    QStringLiteral("Click to switch"));
		}
		p->restore();
	}

	/* Take a new still of the given scenes (all of them when the set is empty). */
	void RefreshThumbs(const QSet<QString> &only = {})
	{
		for (auto it = views.begin(); it != views.end();) {
			// Coal: drop views of scenes that no longer exist (deleted, or replaced by a theme).
			OBSSourceAutoRelease alive = obs_get_source_by_uuid(it.key().toUtf8().constData());
			if (!it.value() || !alive) {
				if (it.value())
					it.value()->deleteLater();
				it = views.erase(it);
				continue;
			}
			if (only.isEmpty() || only.contains(it.key()))
				it.value()->requestUpdate();
			++it;
		}
	}

private:
	QPixmap Thumb(obs_source_t *source) const
	{
		const QString uuid = QString::fromUtf8(obs_source_get_uuid(source));
		QPointer<ThumbnailView> view = views.value(uuid);
		if (!view && App()->thumbnails()) {
			view = App()->thumbnails()->createView(tree, source);
			if (view) {
				QObject::connect(view, &ThumbnailView::updated, tree,
						 [t = QPointer<SceneTree>(tree)]() {
							 if (t)
								 t->viewport()->update();
						 });
				view->requestUpdate();
				views.insert(uuid, view);
			}
		}
		return view ? view->getPixmap() : QPixmap();
	}

	SceneTree *tree;
	mutable QHash<QString, QPointer<ThumbnailView>> views;
};


/* Coal: still snapshots for every scene card, not just the scene on air.
 *
 * A scene that has never been shown has nothing to snapshot: its browser overlays never drew. So every
 * scene is kept "showing" (like a multiview does) while the cards exist, which loads its sources in the
 * background. Each card is then a still image, re-snapped when something in that scene changes (a layer
 * added, removed, moved, shown/hidden or its settings changed), plus a slow safety re-snap. */
class SceneSnapper : public QObject {
public:
	SceneSnapper(SceneTree *tree, SceneCardDelegate *delegate) : QObject(tree), delegate(delegate)
	{
		debounce.setSingleShot(true);
		debounce.setInterval(600);
		connect(&debounce, &QTimer::timeout, this, [this]() {
			QSet<QString> now = dirty;
			dirty.clear();
			this->delegate->RefreshThumbs(now);
		});
		connect(&sync, &QTimer::timeout, this, &SceneSnapper::Sync);
		sync.start(2000);
		Sync();

		// Pages take a moment to load the first time; snap again as they finish.
		for (int ms : {1500, 4000, 9000})
			QTimer::singleShot(ms, this, [this]() { this->delegate->RefreshThumbs(); });
		connect(&slow, &QTimer::timeout, this, [this]() { this->delegate->RefreshThumbs(); });
		slow.start(30000);
	}

	~SceneSnapper() override
	{
		for (auto &kv : scenes)
			obs_source_dec_showing(kv.second.source);
		scenes.clear();
	}

private:
	struct Watched {
		OBSSource source;
		std::vector<OBSSignal> sigs;
		QSet<QString> children;
	};

	static void SceneChanged(void *data, calldata_t *cd)
	{
		auto *self = static_cast<SceneSnapper *>(data);
		obs_scene_t *scene = (obs_scene_t *)calldata_ptr(cd, "scene");
		if (!scene) {
			obs_sceneitem_t *item = (obs_sceneitem_t *)calldata_ptr(cd, "item");
			if (item)
				scene = obs_sceneitem_get_scene(item);
		}
		const QString uuid = scene ? QString::fromUtf8(obs_source_get_uuid(obs_scene_get_source(scene)))
					   : QString();
		QPointer<SceneSnapper> guard(self);
		QMetaObject::invokeMethod(
			self,
			[guard, uuid]() {
				if (guard)
					guard->MarkDirty(uuid);
			},
			Qt::QueuedConnection);
	}

	static void SourceUpdated(void *data, calldata_t *cd)
	{
		auto *self = static_cast<SceneSnapper *>(data);
		obs_source_t *src = (obs_source_t *)calldata_ptr(cd, "source");
		if (!src)
			return;
		const QString uuid = QString::fromUtf8(obs_source_get_uuid(src));
		QPointer<SceneSnapper> guard(self);
		QMetaObject::invokeMethod(
			self,
			[guard, uuid]() {
				if (guard)
					guard->ChildChanged(uuid);
			},
			Qt::QueuedConnection);
	}

	void MarkDirty(const QString &sceneUuid)
	{
		if (!sceneUuid.isEmpty())
			dirty.insert(sceneUuid);
		debounce.start();
		Sync(); // a new layer may need watching
	}

	void ChildChanged(const QString &childUuid)
	{
		for (auto &kv : scenes)
			if (kv.second.children.contains(childUuid))
				dirty.insert(QString::fromStdString(kv.first));
		debounce.start();
	}

	/* Keep the watched set in step with the scenes that exist and the layers inside them. */
	void Sync()
	{
		std::map<std::string, OBSSource> current;
		obs_enum_scenes(
			[](void *p, obs_source_t *src) {
				if (obs_source_is_scene(src))
					(*static_cast<std::map<std::string, OBSSource> *>(p))[obs_source_get_uuid(src)] =
						OBSSource(src);
				return true;
			},
			&current);

		for (auto it = scenes.begin(); it != scenes.end();) {
			if (!current.count(it->first)) {
				obs_source_dec_showing(it->second.source);
				it = scenes.erase(it);
			} else {
				++it;
			}
		}

		for (auto &kv : current) {
			Watched &w = scenes[kv.first];
			if (!w.source) {
				w.source = kv.second;
				obs_source_inc_showing(w.source);
				signal_handler_t *sh = obs_source_get_signal_handler(w.source);
				for (const char *sig : {"item_add", "item_remove", "item_visible", "item_transform",
							"reorder", "refresh"})
					w.sigs.emplace_back(sh, sig, &SceneSnapper::SceneChanged, this);
			}

			QSet<QString> kids;
			obs_scene_enum_items(
				obs_scene_from_source(w.source),
				[](obs_scene_t *, obs_sceneitem_t *item, void *p) {
					obs_source_t *c = obs_sceneitem_get_source(item);
					static_cast<QSet<QString> *>(p)->insert(QString::fromUtf8(obs_source_get_uuid(c)));
					return true;
				},
				&kids);
			w.children = kids;
		}

		// One "update" hook per layer source, shared by every scene that uses it.
		QSet<QString> allKids;
		for (auto &kv : scenes)
			allKids.unite(kv.second.children);
		for (const QString &uuid : allKids) {
			if (childSigs.count(uuid.toStdString()))
				continue;
			OBSSourceAutoRelease c = obs_get_source_by_uuid(uuid.toUtf8().constData());
			if (!c)
				continue;
			childSigs.emplace(uuid.toStdString(), OBSSignal(obs_source_get_signal_handler(c), "update",
								       &SceneSnapper::SourceUpdated, this));
		}
		for (auto it = childSigs.begin(); it != childSigs.end();) {
			if (!allKids.contains(QString::fromStdString(it->first)))
				it = childSigs.erase(it);
			else
				++it;
		}
	}

	SceneCardDelegate *delegate;
	std::map<std::string, Watched> scenes;
	std::map<std::string, OBSSignal> childSigs;
	QSet<QString> dirty;
	QTimer debounce, sync, slow;
};

} // namespace

/* Called from CoalSetupLayout once OBS has set up the scene list. */
void CoalSetupSceneCards(OBSBasic *main, SceneTree *tree)
{
	if (!tree || tree->property("coalCards").toBool())
		return;
	tree->setProperty("coalCards", true);
	auto *delegate = new SceneCardDelegate(tree);
	tree->setItemDelegate(delegate);
	tree->setMouseTracking(true);
	tree->viewport()->setAttribute(Qt::WA_Hover);
	tree->setSpacing(0);
	tree->SetGridItemWidth(300); // as many ~300px cards per row as fit
	tree->SetGridItemHeight(64);
	config_set_bool(App()->GetUserConfig(), "BasicWindow", "gridMode", true);
	tree->SetGridMode(true);

	// Keep ON AIR fresh.
	auto *repaint = new QTimer(tree);
	QObject::connect(repaint, &QTimer::timeout, tree, [tree]() { tree->viewport()->update(); });
	repaint->start(500);
	new SceneSnapper(tree, delegate); // still snapshots of every scene, re-snapped when a scene changes

	// 1-9 switch scenes. Text boxes keep their typing: a focused line edit takes plain keys before shortcuts.
	for (int n = 0; n < 9; n++) {
		auto *sc = new QShortcut(QKeySequence(Qt::Key_1 + n), main);
		sc->setContext(Qt::WindowShortcut);
		QObject::connect(sc, &QShortcut::activated, tree, [tree, n]() {
			if (n < tree->count())
				tree->setCurrentRow(n);
		});
	}
}
