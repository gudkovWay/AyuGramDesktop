/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/reactions/history_view_reactions_strip.h"

#include "data/data_message_reactions.h"
#include "data/data_session.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "main/main_session.h"
#include "ui/effects/frame_generator.h"
#include "ui/animated_icon.h"
#include "ui/painter.h"
#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"

namespace HistoryView::Reactions {
namespace {

constexpr auto kSizeForDownscale = 96;
constexpr auto kCachedIconsLimit = 16;
constexpr auto kCachedIconIdle = crl::time(60000);
constexpr auto kEmojiCacheIndex = 0;
constexpr auto kHoverScaleDuration = crl::time(200);
constexpr auto kHoverScale = 1.24;

[[nodiscard]] int MainReactionSize() {
	return style::ConvertScale(kSizeForDownscale);
}

[[nodiscard]] std::shared_ptr<Ui::AnimatedIcon> CreateIcon(
		not_null<Data::DocumentMedia*> media,
		int size) {
	Expects(media->loaded());

	return std::make_shared<Ui::AnimatedIcon>(Ui::AnimatedIconDescriptor{
		.generator = DocumentIconFrameGenerator(media),
		.sizeOverride = QSize(size, size),
		.colorized = media->owner()->emojiUsesTextColor(),
	});
}

} // namespace

Strip::Strip(
	const style::EmojiPan &st,
	QRect inner,
	int size,
	Fn<void()> update,
	IconFactory iconFactory)
: _st(st)
, _iconFactory(iconFactory
	? std::move(iconFactory)
	: DefaultCachingIconFactory)
, _inner(inner)
, _finalSize(size)
, _update(std::move(update)) {
	style::PaletteChanged(
	) | rpl::on_next([=] {
		invalidateMainReactionImage();
	}, _lifetime);
}

void Strip::invalidateMainReactionImage() {
	if (_mainReactionImage.isNull()
		&& !ranges::contains(_validEmoji, true)) {
		return;
	}
	const auto was = base::take(_mainReactionMedia);
	_mainReactionImage = QImage();
	ranges::fill(_validEmoji, false);
	resolveMainReactionIcon();
}

void Strip::applyList(
		const std::vector<not_null<const Data::Reaction*>> &list,
		AddedButton button,
		bool mainOnly) {
	const auto existingCount = _icons.size()
		- (_button == AddedButton::None ? 0 : 1);
	if (_button == button
		&& existingCount == list.size()
		&& std::equal(
			begin(_icons),
			begin(_icons) + existingCount,
			begin(list),
			[](const ReactionIcons &icon, not_null<const Data::Reaction*> reaction) {
				return icon.id == reaction->id
					&& icon.appearAnimation == reaction->appearAnimation.get()
					&& icon.selectAnimation == reaction->selectAnimation.get();
			})) {
		return;
	}
	const auto selected = _selectedIcon;
	setSelected(-1);
	_loadCacheLifetime.destroy();
	_loadCache.clear();
	_icons.clear();
	_visibleFrom = 0;
	_visibleTill = mainOnly ? std::min(int(list.size()), 1) : int(list.size());
	for (const auto &reaction : list) {
		_icons.push_back({
			.id = reaction->id,
			.appearAnimation = reaction->appearAnimation,
			.selectAnimation = reaction->selectAnimation,
		});
	}
	_button = button;
	if (_button != AddedButton::None) {
		_icons.push_back({ .added = _button });
	}
	setSelected((selected < _icons.size()) ? selected : -1);
	resolveMainReactionIcon();
}

void Strip::paint(
		QPainter &p,
		QPoint position,
		QPoint shift,
		QRect clip,
		float64 scale,
		bool hiding) {
	const auto skip = st::reactionAppearStartSkip;
	const auto animationRect = clip.marginsRemoved({ 0, skip, 0, skip });

	// The vertical corner picker gets the full allowed list on ordinary
	// message hover. Decode only the visible rows and a small lead on scroll.
	if (const auto dy = shift.y(); dy && !hiding && clip.height() > _inner.height()) {
		const auto first = (clip.top() - position.y() - _inner.y()) / dy;
		const auto last = (clip.bottom() - position.y() - _inner.y()) / dy;
		setVisibleRange(std::min(first, last) - 2, std::max(first, last) + 3);
	}

	PainterHighQualityEnabler hq(p);
	const auto countTarget = resolveCountTargetMethod(scale);
	for (auto &icon : _icons) {
		const auto target = countTarget(icon).translated(position);
		position += shift;
		if (target.intersects(clip)) {
			paintOne(
				p,
				icon,
				position - shift,
				target,
				!hiding && target.intersects(animationRect));
		} else if (!hiding) {
			clearStateForHidden(icon);
		}
		if (!hiding) {
			clearStateForSelectFinished(icon);
		}
	}
}

auto Strip::resolveCountTargetMethod(float64 scale) const
-> Fn<QRectF(const ReactionIcons&)> {
	const auto hoveredSize = int(base::SafeRound(_finalSize * kHoverScale));
	const auto basicTargetForScale = [&](int size, float64 scale) {
		const auto remove = size * (1. - scale) / 2.;
		return QRectF(QRect(
			_inner.x() + (_inner.width() - size) / 2,
			_inner.y() + (_inner.height() - size) / 2,
			size,
			size
		)).marginsRemoved({ remove, remove, remove, remove });
	};
	const auto basicTarget = basicTargetForScale(_finalSize, scale);
	return [=](const ReactionIcons &icon) {
		const auto selectScale = icon.selectedScale.value(
			icon.selected ? kHoverScale : 1.);
		if (selectScale == 1.) {
			return basicTarget;
		}
		const auto finalScale = scale * selectScale;
		return (finalScale <= 1.)
			? basicTargetForScale(_finalSize, finalScale)
			: basicTargetForScale(hoveredSize, finalScale / kHoverScale);
	};
}

void Strip::paintOne(
		QPainter &p,
		ReactionIcons &icon,
		QPoint position,
		QRectF target,
		bool allowAppearStart) {
	if (icon.added == AddedButton::Expand) {
		paintExpandIcon(p, position, target);
	} else {
		const auto paintFrame = [&](not_null<Ui::AnimatedIcon*> animation) {
			const auto size = int(std::floor(target.width() + 0.01));
			const auto &textColor = _st.textFg->c;
			const auto frame = animation->frame(
				textColor,
				{ size, size },
				_update);
			p.drawImage(target, frame.image);
		};

		const auto appear = icon.appear.get();
		if (appear && !icon.appearAnimated && allowAppearStart) {
			icon.appearAnimated = true;
			appear->animate(_update);
		}
		if (appear && appear->animating()) {
			paintFrame(appear);
		} else if (const auto select = icon.select.get()) {
			paintFrame(select);
		}
	}
}

void Strip::paintOne(
		QPainter &p,
		int index,
		QPoint position,
		float64 scale) {
	Expects(index >= 0 && index < _icons.size());

	auto &icon = _icons[index];
	const auto countTarget = resolveCountTargetMethod(scale);
	const auto target = countTarget(icon).translated(position);
	paintOne(p, icon, position, target, false);
}

bool Strip::inDefaultState(int index) const {
	Expects(index >= 0 && index < _icons.size());

	const auto &icon = _icons[index];
	return !icon.selected
		&& !icon.selectedScale.animating()
		&& icon.select
		&& !icon.select->animating()
		&& (!icon.appear || !icon.appear->animating());
}

bool Strip::empty() const {
	return _icons.empty();
}

int Strip::count() const {
	return _icons.size();
}

bool Strip::onlyAddedButton() const {
	return (_icons.size() == 1)
		&& (_icons.front().added != AddedButton::None);
}

int Strip::fillChosenIconGetIndex(ChosenReaction &chosen) const {
	const auto i = ranges::find(_icons, chosen.id, &ReactionIcons::id);
	if (i == end(_icons)) {
		return -1;
	}
	const auto &icon = *i;
	if (icon.selectAnimation) {
		// The popup can disappear before the receiver constructs its fly
		// animation. Refresh the handoff even after a long-open selector.
		icon.selectAnimation->owner().reactions().preloadAnimationsFor(icon.id);
	}
	if (const auto &appear = icon.appear; appear && appear->animating()) {
		chosen.icon = appear->frame(_st.textFg->c);
	} else if (const auto &select = icon.select; select && select->valid()) {
		chosen.icon = select->frame(_st.textFg->c);
	}
	return (i - begin(_icons));
}

void Strip::paintExpandIcon(
		QPainter &p,
		QPoint position,
		QRectF target) const {
	const auto to = QRect(
		_inner.x() + (_inner.width() - _finalSize) / 2,
		_inner.y() + (_inner.height() - _finalSize) / 2,
		_finalSize,
		_finalSize
	).translated(position);
	const auto scale = target.width() / to.width();
	if (scale != 1.) {
		p.save();
		p.translate(target.center());
		p.scale(scale, scale);
		p.translate(-target.center());
	}
	auto hq = PainterHighQualityEnabler(p);
	((_finalSize == st::reactionCornerImage)
		? _st.icons.stripExpandDropdown
		: _st.icons.stripExpandPanel).paintInCenter(p, to);
	if (scale != 1.) {
		p.restore();
	}
}

void Strip::setSelected(int index) const {
	const auto set = [&](int index, bool selected) {
		if (index < 0 || index >= _icons.size()) {
			return;
		}
		auto &icon = _icons[index];
		if (icon.selected == selected) {
			return;
		}
		icon.selected = selected;
		icon.selectedScale.start(
			_update,
			selected ? 1. : kHoverScale,
			selected ? kHoverScale : 1.,
			kHoverScaleDuration,
			anim::sineInOut);
		if (selected) {
			const auto skipAnimation = icon.selectAnimated
				|| !icon.appearAnimated
				|| (icon.select && icon.select->animating())
				|| (icon.appear && icon.appear->animating());
			const auto select = skipAnimation ? nullptr : icon.select.get();
			if (select && !icon.selectAnimated) {
				icon.selectAnimated = true;
				select->animate(_update);
			}
		}
	};
	if (_selectedIcon != index) {
		set(_selectedIcon, false);
		_selectedIcon = index;
	}
	set(index, true);
}

auto Strip::selected() const -> std::variant<AddedButton, ReactionId> {
	if (_selectedIcon < 0 || _selectedIcon >= _icons.size()) {
		return {};
	}
	const auto &icon = _icons[_selectedIcon];
	if (icon.added != AddedButton::None) {
		return icon.added;
	}
	return icon.id;
}

int Strip::computeOverSize() const {
	return int(base::SafeRound(_finalSize * kHoverScale));
}

void Strip::clearAppearAnimations(bool mainAppeared) {
	if (mainAppeared) {
		setVisibleRange(0, 1);
	}
	auto main = mainAppeared;
	for (auto &icon : _icons) {
		if (!main) {
			if (icon.selected) {
				setSelected(-1);
			}
			icon.selectedScale.stop();
			if (const auto select = icon.select.get()) {
				select->jumpToStart(nullptr);
			}
			icon.selectAnimated = false;
		}
		if (icon.appearAnimated != main) {
			if (const auto appear = icon.appear.get()) {
				appear->jumpToStart(nullptr);
			}
			icon.appearAnimated = main;
		}
		main = false;
	}
}

void Strip::clearStateForHidden(ReactionIcons &icon) {
	if (const auto appear = icon.appear.get()) {
		appear->jumpToStart(nullptr);
	}
	if (icon.selected) {
		setSelected(-1);
	}
	icon.appearAnimated = false;
	icon.selectAnimated = false;
	if (const auto select = icon.select.get()) {
		select->jumpToStart(nullptr);
	}
	icon.selectedScale.stop();
}

void Strip::clearStateForSelectFinished(ReactionIcons &icon) {
	if (icon.selectAnimated
		&& !icon.select->animating()
		&& !icon.selected) {
		icon.selectAnimated = false;
	}
}

bool Strip::checkIconLoaded(ReactionDocument &entry) const {
	if (!entry.media) {
		return true;
	} else if (!entry.media->loaded()) {
		return false;
	}
	const auto size = (entry.media == _mainReactionMedia)
		? MainReactionSize()
		: _finalSize;
	auto icon = _iconFactory(entry.media.get(), size);
	if (!entry.media->loaded()) {
		// A checked read of the file location in the icon factory
		// could unload the media in case the cache file was removed,
		// so instead of keeping a blank icon start the load again.
		entry.media->checkStickerLarge();
		return false;
	}
	entry.icon = std::move(icon);
	entry.media = nullptr;
	return true;
}

void Strip::setVisibleRange(int from, int till) {
	const auto count = int(_icons.size()) - (_button != AddedButton::None);
	from = std::clamp(from, 0, count);
	till = std::clamp(till, from, count);
	if (from == _visibleFrom && till == _visibleTill) {
		return;
	}
	_visibleFrom = from;
	_visibleTill = till;
	for (auto i = 1; i < count; ++i) {
		if (i >= from && i < till) {
			continue;
		}
		auto &icon = _icons[i];
		icon.appear = nullptr;
		icon.select = nullptr;
		icon.fly = {};
		icon.appearAnimated = false;
		icon.selectAnimated = false;
	}
	// Keep pending views alive until loadIcons has reacquired those still
	// needed. Completed icons in the overlap stay in their ReactionIcons.
	_loadCacheLifetime.destroy();
	const auto previous = base::take(_loadCache);
	loadIcons();
}

void Strip::loadIcons() {
	const auto load = [&](not_null<DocumentData*> document) {
		if (const auto i = _loadCache.find(document); i != end(_loadCache)) {
			return i->second.icon;
		}
		auto &entry = _loadCache.emplace(document).first->second;
		entry.media = document->createMediaView();
		entry.media->checkStickerLarge();
		if (!checkIconLoaded(entry) && !_loadCacheLifetime) {
			document->session().downloaderTaskFinished(
			) | rpl::on_next([=] {
				checkIcons();
			}, _loadCacheLifetime);
		}
		return entry.icon;
	};
	for (auto i = 0; i < int(_icons.size()); ++i) {
		if (i && (i < _visibleFrom || i >= _visibleTill)) {
			continue;
		}
		auto &icon = _icons[i];
		if (!icon.selectAnimation) {
			continue;
		}
		if (!icon.select) {
			icon.select = load(icon.selectAnimation);
		}
		if (icon.appearAnimation && !icon.appear) {
			icon.appear = load(icon.appearAnimation);
		}
		if (!icon.fly.first && !icon.fly.second) {
			auto &data = icon.selectAnimation->owner().reactions();
			icon.fly = data.acquireAnimationsFor(icon.id);
		}
	}
}

void Strip::checkIcons() {
	auto all = true;
	auto changed = false;
	for (auto &[document, entry] : _loadCache) {
		if (!entry.media) {
			continue;
		} else if (checkIconLoaded(entry)) {
			changed = true;
		} else {
			all = false;
		}
	}
	if (all) {
		_loadCacheLifetime.destroy();
	}
	if (changed) {
		loadIcons();
		if (_update) {
			_update();
		}
	}
}

void Strip::resolveMainReactionIcon() {
	if (_icons.empty() || onlyAddedButton()) {
		_mainReactionLifetime.destroy();
		_mainReactionMedia = nullptr;
		_mainReactionImage = QImage();
		_mainReactionIcon = nullptr;
		ranges::fill(_validEmoji, false);
		return;
	}
	const auto main = _icons.front().selectAnimation;
	Assert(main != nullptr);
	_icons.front().appearAnimated = true;
	if (_mainReactionMedia && _mainReactionMedia->owner() == main) {
		if (!_mainReactionLifetime) {
			loadIcons();
		}
		return;
	}
	_mainReactionLifetime.destroy();
	_mainReactionImage = QImage();
	_mainReactionIcon = nullptr;
	ranges::fill(_validEmoji, false);
	_mainReactionMedia = main->createMediaView();
	_mainReactionMedia->checkStickerLarge();
	if (_mainReactionMedia->loaded()) {
		setMainReactionIcon();
	} else {
		waitMainReactionIcon();
	}
}

void Strip::waitMainReactionIcon() {
	if (_mainReactionLifetime) {
		return;
	}
	_mainReactionMedia->owner()->session().downloaderTaskFinished(
	) | rpl::filter([=] {
		return _mainReactionMedia->loaded();
	}) | rpl::take(1) | rpl::on_next([=] {
		setMainReactionIcon();
	}, _mainReactionLifetime);
}

void Strip::setMainReactionIcon() {
	Expects(_mainReactionMedia->loaded());

	_mainReactionLifetime.destroy();
	ranges::fill(_validEmoji, false);
	loadIcons();
	if (!_mainReactionMedia->loaded()) {
		// A checked read of the file location in the icon factory
		// could unload the media in case the cache file was removed,
		// loadIcons() restarted the load, wait for it to finish.
		waitMainReactionIcon();
		return;
	}
	if (const auto &icon = _icons.front().select) {
		if (!icon->frameIndex() && icon->width() == MainReactionSize()) {
			_mainReactionImage = icon->frame(_st.textFg->c);
			return;
		}
	}
	_mainReactionImage = QImage();
	_mainReactionIcon = DefaultIconFactory(
		_mainReactionMedia.get(),
		MainReactionSize());
	if (!_mainReactionMedia->loaded()) {
		// Same unload could happen in this factory call as well.
		_mainReactionIcon = nullptr;
		_mainReactionMedia->checkStickerLarge();
		waitMainReactionIcon();
	}
}

bool Strip::onlyMainEmojiVisible() const {
	if (_icons.empty()) {
		return true;
	}
	const auto &icon = _icons.front();
	if (icon.selected
		|| icon.selectedScale.animating()
		|| (icon.select && icon.select->animating())) {
		return false;
	}
	icon.selectAnimated = false;
	return true;
}

Ui::ImageSubrect Strip::validateEmoji(int frameIndex, float64 scale) {
	const auto area = _inner.size();
	const auto size = int(base::SafeRound(_finalSize * scale));
	const auto result = Ui::ImageSubrect{
		&_emojiParts,
		Ui::RoundAreaWithShadow::FrameCacheRect(
			frameIndex,
			kEmojiCacheIndex,
			area),
	};
	if (_validEmoji[frameIndex]) {
		return result;
	} else if (_emojiParts.isNull()) {
		_emojiParts = Ui::RoundAreaWithShadow::PrepareFramesCache(area);
	}

	auto p = QPainter(result.image);
	const auto ratio = style::DevicePixelRatio();
	const auto position = result.rect.topLeft() / ratio;
	p.setCompositionMode(QPainter::CompositionMode_Source);
	p.fillRect(QRect(position, result.rect.size() / ratio), Qt::transparent);
	if (_mainReactionImage.isNull()
		&& _mainReactionIcon) {
		_mainReactionImage = base::take(_mainReactionIcon)->frame(
			_st.textFg->c);
	}
	if (!_mainReactionImage.isNull()) {
		const auto target = QRect(
			(_inner.width() - size) / 2,
			(_inner.height() - size) / 2,
			size,
			size
		).translated(position);

		p.drawImage(target, _mainReactionImage.scaled(
			target.size() * ratio,
			Qt::IgnoreAspectRatio,
			Qt::SmoothTransformation));
	}

	_validEmoji[frameIndex] = true;
	return result;
}

int CachedIconFactory::cacheCount() const {
	return int(_cache.size());
}

void CachedIconFactory::compactCache(bool aggressive) {
	if (aggressive) {
		_cache.clear();
		return;
	}
	const auto cutoff = crl::now() - kCachedIconIdle;
	for (auto i = _cache.begin(); i != end(_cache);) {
		if (i->second.lastUsed <= cutoff) {
			i = _cache.erase(i);
		} else {
			++i;
		}
	}
}

IconFactory CachedIconFactory::createMethod() {
	return [=](not_null<Data::DocumentMedia*> media, int size) {
		const auto owned = media->owner()->createMediaView();
		const auto now = crl::now();
		const auto i = _cache.find(owned);
		if (i != end(_cache) && i->second.size == size) {
			i->second.lastUsed = now;
			return i->second.icon;
		}
		auto result = DefaultIconFactory(media, size);
		if (media->loaded()) {
			// Active strips own their icons independently of this warm cache.
			if (i == end(_cache) && _cache.size() >= kCachedIconsLimit) {
				auto oldest = _cache.begin();
				for (auto j = oldest; j != end(_cache); ++j) {
					if (j->second.lastUsed < oldest->second.lastUsed) {
						oldest = j;
					}
				}
				_cache.erase(oldest);
			}
			_cache.emplace_or_assign(owned, Entry{ result, now, size });
		}
		return result;
	};
}

std::shared_ptr<Ui::AnimatedIcon> DefaultIconFactory(
		not_null<Data::DocumentMedia*> media,
		int size) {
	return CreateIcon(media, size);
}

std::shared_ptr<Ui::AnimatedIcon> DefaultCachingIconFactory(
		not_null<Data::DocumentMedia*> media,
		int size) {
	auto &factory = media->owner()->session().cachedReactionIconFactory();
	return factory.createMethod()(media, size);
}

} // namespace HistoryView::Reactions
