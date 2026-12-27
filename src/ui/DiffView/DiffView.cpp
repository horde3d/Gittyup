//
//          Copyright (c) 2016, Scientific Toolworks, Inc.
//
// This software is licensed under the MIT License. The LICENSE.md file
// describes the conditions under which this software may be distributed.
//
// Author: Jason Haslam
//

#include "DiffView.h"
#include "HunkWidget.h"
#include "HunkTextEditor.h"
#include "FileWidget.h"
#include "ui/RepoView.h"
#include "DisclosureButton.h"
#include "CommentWidget.h"
#include "ui/DiffTreeModel.h"
#include "ui/DoubleTreeWidget.h"
#include "ui/HotkeyManager.h"
#include "ui/ProgressIndicator.h"
#include "conf/Constants.h"
#include "git/Blob.h"
#include "git/Tree.h"
#include <QApplication>
#include <QCoreApplication>
#include <QFileInfo>
#include <QPainter>
#include <QScrollBar>
#include <QPushButton>
#include <QMimeData>
#include <QPointer>
#include <QScopedValueRollback>
#include <QSet>

namespace {

bool copy(const QString &source, const QDir &targetDir) {
  // Disallow copy into self.
  if (source.startsWith(targetDir.path()))
    return false;

  QFileInfo info(source);
  QString name = info.fileName();
  QString target = targetDir.filePath(name);
  if (!info.isDir())
    return QFile::copy(source, target);

  if (!targetDir.mkdir(name))
    return false;

  for (const QFileInfo &entry :
       QDir(source).entryInfoList(DiffViewStyle::kFilters)) {
    if (!copy(entry.filePath(), target))
      return false;
  }

  return true;
}

} // namespace

static Hotkey moveHalfPageDownHotKey = HotkeyManager::registerHotkey(
    "d", "diffView/moveHalfPageDownHotKey", "DiffView/Move Half Page Down");

static Hotkey moveHalfPageUpHotKey = HotkeyManager::registerHotkey(
    "w", "diffView/moveHalfPageUpHotKey", "DiffView/Move Half Page Up");

DiffView::DiffView(const git::Repository &repo, QWidget *parent)
    : QScrollArea(parent), mParent(parent) {
  setStyleSheet(DiffViewStyle::kStyleSheet);
  setAcceptDrops(true);
  setWidgetResizable(true);
  setFocusPolicy(Qt::NoFocus);
  setContextMenuPolicy(Qt::ActionsContextMenu);

  mPlugins = Plugin::plugins(repo);

  // Update comments.
  if (Repository *remote = RepoView::parentView(this)->remoteRepo()) {
    connect(remote->account(), &Account::commentsReady, this,
            [this, remote](Repository *repo, const QString &oid,
                           const Account::CommitComments &comments) {
              if (repo != remote)
                return;

              RepoView *view = RepoView::parentView(this);
              QList<git::Commit> commits = view->commits();
              if (commits.size() != 1 || oid != commits.first().id().toString())
                return;

              mComments = comments;

              // Invalidate editors.
              for (FileWidget *file : mFiles) {
                if (!file)
                  continue;
                for (HunkWidget *hunk : file->hunks())
                  hunk->invalidate();
              }

              // Load commit comments.
              updateCommentWidget();
            });
  }

  QShortcut *shortcut = new QShortcut(this);
  moveHalfPageDownHotKey.use(shortcut);
  connect(shortcut, &QShortcut::activated, [this] { moveHalfPageDown(); });

  shortcut = new QShortcut(this);
  moveHalfPageUpHotKey.use(shortcut);
  connect(shortcut, &QShortcut::activated, [this] { moveHalfPageUp(); });

  connect(&mTimer, &QTimer::timeout, this, [this] {
    ++mProgress;
    if (mLoadingFadein < 1.0f)
      mLoadingFadein += 0.1;
    viewport()->update();
  });

  // Coalesce releasing editors while scrolling.
  mReleaseTimer.setSingleShot(true);
  mReleaseTimer.setInterval(250);
  connect(&mReleaseTimer, &QTimer::timeout, this, &DiffView::releaseHidden);
  connect(verticalScrollBar(), &QScrollBar::valueChanged, this,
          &DiffView::scheduleEditorRelease);

  // Create the files that scroll into view right away, so that their
  // placeholders aren't shown. Sizes change while loading, which can reveal
  // more files.
  connect(verticalScrollBar(), &QScrollBar::valueChanged, this,
          &DiffView::updateVisibleFiles);
  mVisibleFilesTimer.setSingleShot(true);
  mVisibleFilesTimer.setInterval(0);
  connect(&mVisibleFilesTimer, &QTimer::timeout, this,
          &DiffView::updateVisibleFiles);
  connect(verticalScrollBar(), &QScrollBar::rangeChanged, this,
          &DiffView::scheduleVisibleFilesUpdate);
}

DiffView::~DiffView() {}

void DiffView::setLoading(bool loading) {
  if (loading) {
    mProgress = 0;
    mLoadingFadein = 0;
    mTimer.start(50);
  } else {
    mTimer.stop();
  }

  viewport()->update();
}

void DiffView::paintEvent(QPaintEvent *event) {
  QScrollArea::paintEvent(event);

  if (!mDiff.isValid()) {
    QPainter painter(viewport());
    QRect indicator(QPoint(0, 0), ProgressIndicator::size());
    indicator.moveCenter(viewport()->rect().center());
    ProgressIndicator::paint(&painter, indicator,
                             palette().color(QPalette::WindowText),
                             mLoadingFadein, mProgress);
  }
}

QWidget *DiffView::file(int index) {
  if (index < 0 || index >= mFiles.size())
    return nullptr;

  return loadFile(index);
}

void DiffView::setDiff(const git::Diff &diff) {
  RepoView *view = RepoView::parentView(this);
  git::Repository repo = view->repo();

  // Clear state. The widgets are deleted along with the old content widget.
  clearFiles();
  mComments = Account::CommitComments();
  mSelectedFilesValid = false;
  resetSearch();
  // Settings like the font size may have changed.
  mPlaceholderBase = -1;
  mFileHeightSum = 0;
  mFileHeightCount = 0;
  mPlaceholderEstimate = 0;

  // Set data.
  mDiff = diff;

  // Create a new widget.
  QWidget *widget = new QWidget(this);
  setWidget(widget);

  // Disable painting the background.
  // This allows drawing content over the border shadow.
  widget->setStyleSheet(".QWidget {background-color: transparent}");

  // Begin layout.
  QVBoxLayout *layout = new QVBoxLayout(widget);
  layout->setSpacing(4);
  layout->setSizeConstraint(QLayout::SetMinAndMaxSize);

  mFileWidgetLayout = new QVBoxLayout();

  if (!diff.isValid()) {
    if (repo.isHeadUnborn()) {
      QPushButton *button =
          new QPushButton(QIcon(":/file.png"), tr("Add new file"));
      button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
      button->setStyleSheet("color: #484848");
      button->setIconSize(QSize(32, 32));
      button->setFlat(true);

      QFont buttonFont = button->font();
      buttonFont.setPointSize(24);
      button->setFont(buttonFont);

      // Open new editor associated with this view.
      connect(button, &QPushButton::clicked, view, &RepoView::newEditor);

      QLabel *label =
          new QLabel(tr("Or drag files here to copy into the repository"));
      label->setStyleSheet("color: #696969");
      label->setAlignment(Qt::AlignHCenter);

      QFont labelFont = label->font();
      labelFont.setPointSize(18);
      label->setFont(labelFont);

      layout->addStretch();
      layout->addWidget(button, 0, Qt::AlignHCenter);
      layout->addWidget(label, 0, Qt::AlignHCenter);
      layout->addStretch();
    }

    layout->addLayout(mFileWidgetLayout);
    layout->addSpacerItem(new QSpacerItem(
        0, 0, QSizePolicy::Expanding,
        QSizePolicy::Expanding)); // so the file is always starting from top and
                                  // is not distributed over the hole diff view
    return;
  }

  layout->addLayout(mFileWidgetLayout);
  layout->addSpacerItem(new QSpacerItem(
      0, 0, QSizePolicy::Expanding,
      QSizePolicy::Expanding)); // so the file is always starting from top and
                                // is not distributed over the hole diff view

  // Generate a diff between the head tree and index.
  loadStagedPatches();
  rebuildFiles();

  // Request comments for this diff.
  if (Repository *remoteRepo = view->remoteRepo()) {
    QList<git::Commit> commits = view->commits();
    if (commits.size() == 1) {
      QString oid = commits.first().id().toString();
      remoteRepo->account()->requestComments(remoteRepo, oid);
    }
  }

  // connect(repo.notifier(), &git::RepositoryNotifier::indexChanged, this,
  // &DiffView::indexChanged);
}

bool DiffView::scrollToFile(int index) {
  // Ensure that the given index is loaded.
  if (!file(index))
    return false;

  // Finish layout by processing events. May cause a new diff to
  // be loaded. In that case the scroll widget will be different.
  QWidget *ptr = widget();
  QCoreApplication::processEvents();
  if (widget() != ptr || index >= mFiles.size())
    return false;

  // Scroll to the widget.
  verticalScrollBar()->setValue(fileSlot(index)->y());
  return true;
}

void DiffView::enable(bool enable) { mEnabled = enable; }

void DiffView::setModel(DiffTreeModel *model) {
  if (mDiffTreeModel)
    disconnect(mDiffTreeModel, nullptr, this, nullptr);

  mDiffTreeModel = model;
  connect(mDiffTreeModel, &DiffTreeModel::dataChanged, this,
          &DiffView::diffTreeModelDataChanged);
}

void DiffView::loadStagedPatches() {
  RepoView *view = RepoView::parentView(this);
  git::Repository repo = view->repo();
  mStagedPatches.clear();
  // Generate a diff between the head tree and index.
  if (mDiff.isStatusDiff()) {
    if (git::Reference head = repo.head()) {
      if (git::Commit commit = head.target()) {
        mStagedDiff = repo.diffTreeToIndex(commit.tree());
        for (int i = 0; i < mStagedDiff.count(); ++i)
          mStagedPatches[mStagedDiff.name(i)] = i;
      }
    }
  }
}

void DiffView::diffTreeModelDataChanged(const QModelIndex &topLeft,
                                        const QModelIndex &bottomRight,
                                        const QVector<int> &roles) {
  assert(topLeft == bottomRight);

  if (!topLeft.isValid())
    return;
  if (roles[0] != Qt::CheckStateRole)
    return;

  QString modelName = topLeft.data(Qt::DisplayRole).toString();

  git::Index::StagedState stageState = static_cast<git::Index::StagedState>(
      topLeft.data(Qt::CheckStateRole).toInt());

  for (auto file : mFiles) {
    if (file &&
        file->modelIndex().internalPointer() == topLeft.internalPointer()) {

      // Respond to index changes only when file is visible in the diffview
      loadStagedPatches();
      mStagedPatchesStale = false;

      QString filename = file->name();
      git::Patch stagedPatch;
      const int index = mStagedPatches.value(file->name(), -1);
      if (index != -1)
        stagedPatch = mStagedDiff.patch(index);
      file->updateHunks(stagedPatch);
      file->setStageState(stageState);

      return;
    }
  }

  // Files created later need the new staged state.
  mStagedPatchesStale = true;
}

void DiffView::updateFiles() {
  mSelectedFilesValid = false;
  resetSearch();
  rebuildFiles();
}

QList<TextEditor *> DiffView::editors() {
  QList<TextEditor *> editors;
  for (FileWidget *file : mFiles) {
    if (!file)
      continue;
    for (HunkWidget *hunk : file->hunks()) {
      if (hunk->hasEditor())
        editors.append(hunk->editor(false));
    }
  }

  return editors;
}

int DiffView::placeholderHeight(int lines) {
  if (mPlaceholderBase < 0) {
    if (!mProbe) {
      mProbe = new HunkTextEditor(this);
      mProbe->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
      mProbe->hide();
    }

    // An editor without content reports the height of its line count. Loaded
    // hunks end with a newline, which adds an empty line.
    mProbe->setLineCount(1);
    mPlaceholderBase = mProbe->sizeHint().height();
    mProbe->setLineCount(2);
    mPlaceholderLineHeight = mProbe->sizeHint().height() - mPlaceholderBase;
  }

  return mPlaceholderBase + qMax(lines, 0) * mPlaceholderLineHeight;
}

int DiffView::createVisibleEditors() {
  int top = verticalScrollBar()->value();
  int bottom = top + viewport()->height();
  int created = 0;
  for (FileWidget *file : mFiles) {
    if (!file)
      continue;

    QRect fileRect = file->geometry();
    if (fileRect.bottom() < top || fileRect.top() > bottom)
      continue;

    for (HunkWidget *hunk : file->hunks()) {
      if (hunk->hasEditor() || hunk->isHidden())
        continue;

      QRect rect = hunk->geometry().translated(fileRect.topLeft());
      if (rect.bottom() >= top && rect.top() <= bottom) {
        hunk->editor();
        ++created;
      }
    }
  }

  return created;
}

void DiffView::scheduleEditorRelease() {
  // Don't postpone it while scrolling continuously.
  if (!mReleaseTimer.isActive())
    mReleaseTimer.start();
}

void DiffView::releaseHidden() {
  // Keep a margin of one viewport, so that scrolling back and forth a little
  // doesn't recreate editors.
  int height = viewport()->height();
  int top = verticalScrollBar()->value() - height;
  int bottom = verticalScrollBar()->value() + 2 * height;
  QWidget *focus = QApplication::focusWidget();
  bool popup = QApplication::activePopupWidget();
  for (int i = 0; i < mFiles.size(); ++i) {
    FileWidget *file = mFiles.at(i);
    // Files that haven't been laid out yet have no position.
    if (!file || file->geometry().isEmpty())
      continue;

    QRect fileRect = file->geometry();
    if (fileRect.bottom() < top || fileRect.top() > bottom) {
      // Keep files the user interacts with or that have unsaved choices, and
      // the current search match.
      bool used =
          popup || (focus && file->isAncestorOf(focus)) ||
          file->hasUnsavedResolution() ||
          (mCurrentMatchEditor && file->isAncestorOf(mCurrentMatchEditor));
      if (!used) {
        releaseFile(i);
        continue;
      }
    }

    for (HunkWidget *hunk : file->hunks()) {
      // Hunks that haven't been laid out yet have no position.
      if (!hunk->hasEditor() || hunk->geometry().isEmpty() ||
          hunk->editor(false) == mCurrentMatchEditor)
        continue;

      QRect rect = hunk->geometry().translated(fileRect.topLeft());
      if (rect.bottom() < top || rect.top() > bottom)
        hunk->releaseEditor();
    }
  }
}

void DiffView::ensureVisible(TextEditor *editor, int pos) {
  HunkWidget *hunk = static_cast<HunkWidget *>(editor->parentWidget());
  hunk->header()->button()->setChecked(true);

  FileWidget *file = static_cast<FileWidget *>(hunk->parentWidget());
  file->header()->disclosureButton()->setChecked(true);

  QPointer<TextEditor> current(editor);
  scrollToMatch(current, pos, 0, -1);
}

void DiffView::scrollToMatch(QPointer<TextEditor> editor, int pos, int pass,
                             int lastY) {
  QTimer::singleShot(0, this, [this, editor, pos, pass, lastY] {
    if (!editor || editor->selectionStart() != pos)
      return;

    auto file =
        static_cast<FileWidget *>(editor->parentWidget()->parentWidget());
    if (!mFiles.contains(file))
      return;

    int y =
        editor->mapTo(widget(), QPoint(0, editor->pointYFromPosition(pos))).y();
    QScrollBar *scrollBar = verticalScrollBar();
    int val = scrollBar->value();
    int step = scrollBar->pageStep();
    if (y < val || y + editor->textHeight(0) > val + step)
      scrollBar->setValue(y - step / 2);

    // Editors created for hunks that become visible can differ in height from
    // their placeholders and move the match, so check again once the layout
    // has caught up.
    int created = createVisibleEditors();
    if ((created || y != lastY) && pass < 10)
      scrollToMatch(editor, pos, pass + 1, y);
  });
}

void DiffView::resetSearch() {
  mSearchText.clear();
  mSearchHighlight = false;
  mMatches.clear();
  mCurrentMatch = -1;
  mCurrentMatchEditor = nullptr;
  mSearchTexts.clear();
}

void DiffView::clearSearch() {
  if (mSearchHighlight) {
    for (TextEditor *editor : editors())
      editor->clearHighlights();
  }

  resetSearch();
}

void DiffView::applySearchHighlight(TextEditor *editor) {
  if (mSearchHighlight && !mSearchText.isEmpty())
    editor->highlightAll(mSearchText);
}

int DiffView::searchAll(const QString &text) {
  findMatches(text);

  mSearchHighlight = !text.isEmpty();
  for (TextEditor *editor : editors()) {
    if (mSearchHighlight)
      editor->highlightAll(text);
    else
      editor->clearHighlights();
  }

  return mMatches.size();
}

void DiffView::searchNext(const QString &text, bool forward, bool advance,
                          bool indicator) {
  // The text can change without a new search, e.g. by using the selection.
  if (text != mSearchText)
    findMatches(text);

  int count = mMatches.size();
  if (!count)
    return;

  if (mCurrentMatch < 0)
    mCurrentMatch = forward ? 0 : count - 1;
  else if (advance || !forward)
    mCurrentMatch = (mCurrentMatch + (forward ? 1 : -1) + count) % count;

  showMatch(mMatches.at(mCurrentMatch), indicator);
}

void DiffView::showMatch(const SearchMatch &match, bool indicator) {
  // Create the file of the match and its hunks up to the match. Skipped hunks
  // only create their editors once they become visible.
  if (match.file >= mFiles.size())
    return;

  FileWidget *file = loadFile(match.file);
  if (!file)
    return;

  file->fetchAll(match.hunk);
  QList<HunkWidget *> hunks = file->hunks();
  if (match.hunk >= hunks.size())
    return;

  TextEditor *editor = hunks.at(match.hunk)->editor();
  if (mCurrentMatchEditor && mCurrentMatchEditor != editor)
    mCurrentMatchEditor->setCurrentMatch(-1, 0);
  mCurrentMatchEditor = editor;

  if (indicator)
    editor->setCurrentMatch(match.pos, match.length);
  else
    editor->setSel(match.pos, match.pos + match.length);

  ensureVisible(editor, match.pos);
}

void DiffView::refreshSearch(int file) {
  mSearchTexts.remove(file);
  if (mSearchText.isEmpty())
    return;

  // Keep the current match, which is still there after adding the file.
  SearchMatch current{-1, -1, -1, 0};
  if (mCurrentMatch >= 0)
    current = mMatches.at(mCurrentMatch);

  findMatches(mSearchText);
  for (int i = 0; i < mMatches.size(); ++i) {
    const SearchMatch &match = mMatches.at(i);
    if (match.file == current.file && match.hunk == current.hunk &&
        match.pos == current.pos) {
      mCurrentMatch = i;
      break;
    }
  }

  emit searchMatchesChanged(mMatches.size());
}

void DiffView::findMatches(const QString &text) {
  mSearchText = text;
  mMatches.clear();
  mCurrentMatch = -1;
  if (text.isEmpty() || !mDiff.isValid())
    return;

  git::Repository repo = RepoView::parentView(this)->repo();
  int files = selectedFileIndices().size();
  for (int f = 0; f < files; ++f) {
    auto it = mSearchTexts.constFind(f);
    if (it == mSearchTexts.constEnd())
      it = mSearchTexts.insert(f, hunkTexts(f, repo));

    const QList<QString> &hunks = it.value();
    for (int h = 0; h < hunks.size(); ++h) {
      // Editors address their text in UTF-8 bytes.
      QStringView content(hunks.at(h));
      int bytes = 0;
      int last = 0;
      int i = content.indexOf(text, 0, Qt::CaseInsensitive);
      while (i >= 0) {
        int pos = bytes + content.mid(last, i - last).toUtf8().size();
        int length = content.mid(i, text.length()).toUtf8().size();
        mMatches.append({f, h, pos, length});
        bytes = pos + length;
        last = i + text.length();
        i = content.indexOf(text, last, Qt::CaseInsensitive);
      }
    }
  }
}

QList<QString> DiffView::hunkTexts(int file,
                                   const git::Repository &repo) const {
  int pidx = selectedFileIndices()
                 .at(file)
                 .data(DiffTreeModel::PatchIndexRole)
                 .toInt();
  git::Patch patch = mDiff.patch(pidx);
  if (!patch.isValid())
    return {};

  // Only search text that the hunks show.
  QString path = repo.workdir().filePath(patch.name());
  FileWidget *fileWidget = file < mFiles.size() ? mFiles.at(file) : nullptr;
  if (fileWidget) {
    if (!fileWidget->hasSearchableText())
      return {};
  } else if (patch.isBinary() || patch.isLfsPointer() ||
             (!mLargeDiffsLoaded.contains(file) &&
              FileWidget::isTooLargeToAutoLoad(patch, path))) {
    return {};
  }

  if (patch.isUntracked()) {
    QFile dev(path);
    if (QFileInfo(path).isDir() || !dev.open(QFile::ReadOnly))
      return {};

    QByteArray content = dev.readAll();
    if (git::Blob::isBinary(content.left(kMaxReadBinary)))
      return {};

    return {repo.decode(content)};
  }

  // Mirrors the text HunkWidget::load() puts into the editor.
  QList<QString> texts;
  for (int h = 0; h < patch.count(); ++h) {
    // A resolved conflict only shows the context and the chosen side.
    char chosen = 0;
    if (patch.isConflicted()) {
      switch (patch.conflictResolution(h)) {
        case git::Patch::Ours:
          chosen = 'O';
          break;
        case git::Patch::Theirs:
          chosen = 'T';
          break;
        case git::Patch::Unresolved:
          break;
      }
    }

    QByteArray content;
    int lines = patch.lineCount(h);
    for (int l = 0; l < lines; ++l) {
      char origin = patch.lineOrigin(h, l);
      if (chosen && origin != GIT_DIFF_LINE_CONTEXT && origin != chosen)
        continue;

      if (origin == GIT_DIFF_LINE_CONTEXT_EOFNL ||
          origin == GIT_DIFF_LINE_ADD_EOFNL ||
          origin == GIT_DIFF_LINE_DEL_EOFNL)
        content += '\n';
      else
        content += patch.lineContent(h, l);
    }
    texts.append(repo.decode(content));
  }

  return texts;
}

void DiffView::dropEvent(QDropEvent *event) {
  if (event->dropAction() != Qt::CopyAction)
    return;

  event->acceptProposedAction();

  // Copy files into the workdir.
  RepoView *view = RepoView::parentView(this);
  git::Repository repo = view->repo();
  for (const QUrl &url : event->mimeData()->urls()) {
    if (url.isLocalFile())
      copy(url.toString(DiffViewStyle::kUrlFormat), repo.workdir());
  }

  // FIXME: Work dir changed?
  view->refresh();
}

void DiffView::dragEnterEvent(QDragEnterEvent *event) {
  if (event->mimeData()->hasUrls())
    event->acceptProposedAction();
}

const QList<QModelIndex> &DiffView::selectedFileIndices() const {
  if (mSelectedFilesValid)
    return mSelectedFiles;

  auto dtw = static_cast<DoubleTreeWidget *>(mParent);
  QSet<QModelIndex> seen;
  mSelectedFiles.clear();
  for (const QModelIndex &index : dtw->selectedIndices()) {
    for (const QModelIndex &file : mDiffTreeModel->modelIndices(index)) {
      if (!seen.contains(file)) {
        seen.insert(file);
        mSelectedFiles.append(file);
      }
    }
  }

  mSelectedFilesValid = true;
  return mSelectedFiles;
}

void DiffView::clearFiles() {
  mFiles.clear();
  mFilePlaceholders.clear();
  mExactPlaceholders.clear();
  mLargeDiffsLoaded.clear();
  mStagedPatchesStale = false;
}

QWidget *DiffView::fileSlot(int index) const {
  if (FileWidget *file = mFiles.at(index))
    return file;
  return mFilePlaceholders.at(index);
}

QWidget *DiffView::createFilePlaceholder(int height) {
  QWidget *placeholder = new QWidget(widget());
  placeholder->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
  placeholder->setFixedHeight(height);
  // Hidden widgets don't take any space in the layout.
  placeholder->show();
  return placeholder;
}

int DiffView::estimatedFileHeight() {
  if (mFileHeightCount > 0)
    return mFileHeightSum / mFileHeightCount;

  // Without any file to go by, assume headers and a hunk with a few lines.
  return 60 + placeholderHeight(8);
}

void DiffView::rebuildFiles() {
  for (int i = 0; i < mFiles.size(); ++i) {
    QWidget *slot = fileSlot(i);
    mFileWidgetLayout->removeWidget(slot);
    slot->hide();
    slot->deleteLater();
  }
  clearFiles();

  if (mDiff.isValid()) {
    int count = selectedFileIndices().size();
    mPlaceholderEstimate = estimatedFileHeight();
    mFiles.resize(count);
    mExactPlaceholders.resize(count);
    mFilePlaceholders.reserve(count);
    for (int i = 0; i < count; ++i) {
      QWidget *placeholder = createFilePlaceholder(mPlaceholderEstimate);
      mFileWidgetLayout->addWidget(placeholder);
      mFilePlaceholders.append(placeholder);
    }
  }

  updateCommentWidget();
  updateVisibleFiles();
}

FileWidget *DiffView::loadFile(int index) {
  if (FileWidget *file = mFiles.at(index))
    return file;

  RepoView *view = RepoView::parentView(this);
  const QModelIndex &modelIndex = selectedFileIndices().at(index);
  int pidx = modelIndex.data(DiffTreeModel::PatchIndexRole).toInt();
  git::Patch patch = mDiff.patch(pidx);
  if (!patch.isValid()) {
    // This diff is stale. Refresh the view.
    QTimer::singleShot(0, [view]() { view->refresh(); });
    return nullptr;
  }

  if (mStagedPatchesStale) {
    loadStagedPatches();
    mStagedPatchesStale = false;
  }

  auto state = static_cast<git::Index::StagedState>(
      modelIndex.data(Qt::CheckStateRole).toInt());

  git::Patch staged;
  const int stagedIndex = mStagedPatches.value(patch.name(), -1);
  if (stagedIndex != -1)
    staged = mStagedDiff.patch(stagedIndex);

  git::Repository repo = view->repo();
  QString name = patch.name();
  QString path = repo.workdir().filePath(name);
  bool submodule = repo.lookupSubmodule(name).isValid();
  FileWidget *file = new FileWidget(this, mDiff, patch, staged, modelIndex,
                                    name, path, submodule, widget());
  file->setStageState(state);

  QWidget *placeholder = mFilePlaceholders.at(index);
  delete mFileWidgetLayout->replaceWidget(placeholder, file);
  delete placeholder;
  mFilePlaceholders[index] = nullptr;
  mFiles[index] = file;
  file->show();

  if (file->isEmpty()) {
    DisclosureButton *button = file->header()->disclosureButton();
    button->setChecked(false);
    button->setEnabled(false);
  }

  // Show a large diff again that was loaded before the file was released.
  if (mLargeDiffsLoaded.contains(index))
    file->loadLargeDiff();

  // Respond to diagnostic signal.
  connect(file, &FileWidget::diagnosticAdded, this, &DiffView::diagnosticAdded);
  connect(file, &FileWidget::stageStateChanged,
          [this](const QModelIndex index, int state) {
            /*emit fileStageStateChanged(state);*/
            mDiffTreeModel->setData(index, state, Qt::CheckStateRole);
          });
  connect(file, &FileWidget::diffLoaded, this, [this, index] {
    mLargeDiffsLoaded.insert(index);
    refreshSearch(index);
  });
  connect(file, &FileWidget::discarded, [this](const QModelIndex &index) {
    RepoView *view = RepoView::parentView(this);
    if (!mDiffTreeModel->discard(index)) {
      QString name = index.data(Qt::DisplayRole).toString();
      LogEntry *parent = view->addLogEntry(name, FileWidget::tr("Discard"));
      view->error(parent, FileWidget::tr("discard"), name);
    }
    view->refresh();
  });

  return file;
}

void DiffView::releaseFile(int index) {
  FileWidget *file = mFiles.at(index);
  if (!file)
    return;

  // Everything the file showed is restored from the patches and the index
  // when it's loaded again. Its placeholder keeps the height, so that the
  // content doesn't move.
  QWidget *placeholder = createFilePlaceholder(file->height());
  delete mFileWidgetLayout->replaceWidget(file, placeholder);
  mFilePlaceholders[index] = placeholder;
  mExactPlaceholders[index] = true;
  mFiles[index] = nullptr;
  file->hide();
  file->deleteLater();
}

void DiffView::scheduleVisibleFilesUpdate() { mVisibleFilesTimer.start(); }

void DiffView::updateVisibleFiles() {
  if (mUpdatingFiles || mFiles.isEmpty() || !isVisible() || !widget())
    return;

  QScopedValueRollback<bool> guard(mUpdatingFiles, true);

  // Apply pending size changes, so that the positions are up to date.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);

  // Keep the content at the top of the viewport in place when files above it
  // change their height.
  QScrollBar *scrollBar = verticalScrollBar();
  int anchor = -1;
  int anchorOffset = 0;
  for (int i = 0; i < mFiles.size(); ++i) {
    QRect rect = fileSlot(i)->geometry();
    if (rect.bottom() >= scrollBar->value()) {
      anchor = i;
      anchorOffset = scrollBar->value() - rect.top();
      break;
    }
  }

  auto restoreAnchor = [&] {
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
    if (anchor >= 0)
      scrollBar->setValue(fileSlot(anchor)->geometry().top() + anchorOffset);
  };

  QList<QPointer<FileWidget>> created;
  for (int pass = 0; pass < 10; ++pass) {
    // Prepare a bit beyond the viewport, to avoid showing placeholders.
    int margin = viewport()->height() / 2;
    int top = scrollBar->value() - margin;
    int bottom = scrollBar->value() + viewport()->height() + margin;
    bool changed = false;
    for (int i = 0; i < mFiles.size(); ++i) {
      QRect rect = fileSlot(i)->geometry();
      if (rect.bottom() < top)
        continue;
      if (rect.top() > bottom)
        break;

      FileWidget *file = mFiles.at(i);
      if (!file) {
        if ((file = loadFile(i))) {
          if (!mExactPlaceholders.at(i))
            created.append(file);
          changed = true;
        }
        continue;
      }

      // Create more hunks while the area reserved for them is visible.
      QRect unfetched = file->unfetchedRect();
      if (!unfetched.isNull() && rect.top() + unfetched.top() <= bottom &&
          file->canFetchMore()) {
        file->fetchMore();
        changed = true;
      }
    }

    if (!changed)
      break;

    restoreAnchor();
  }

  // Estimate the files that weren't loaded yet from the ones that were.
  for (FileWidget *file : created) {
    if (file) {
      mFileHeightSum += file->height();
      ++mFileHeightCount;
    }
  }

  int estimate = estimatedFileHeight();
  if (qAbs(estimate - mPlaceholderEstimate) > mPlaceholderEstimate / 5) {
    mPlaceholderEstimate = estimate;
    for (int i = 0; i < mFiles.size(); ++i) {
      if (!mFiles.at(i) && !mExactPlaceholders.at(i))
        mFilePlaceholders.at(i)->setFixedHeight(estimate);
    }
    restoreAnchor();
  }

  scheduleEditorRelease();
}

void DiffView::updateCommentWidget() {
  delete mCommentWidget.data();

  // Comments are only shown with all files of the commit.
  if (!widget() || !mDiff.isValid() || mComments.comments.isEmpty() ||
      mFiles.size() != mDiff.count())
    return;

  mCommentWidget = new CommentWidget(mComments.comments, widget());
  static_cast<QVBoxLayout *>(widget()->layout())->addWidget(mCommentWidget);
}

void DiffView::resizeEvent(QResizeEvent *event) {
  QScrollArea::resizeEvent(event);
  scheduleVisibleFilesUpdate();
}

void DiffView::showEvent(QShowEvent *event) {
  QScrollArea::showEvent(event);
  scheduleVisibleFilesUpdate();
}

void DiffView::indexChanged(const QStringList &paths) {
  //    // Respond to index changes.
  //    RepoView *view = RepoView::parentView(this);
  //    git::Repository repo = view->repo();

  //    mStagedPatches.clear();
  //    // Generate a diff between the head tree and index.
  //    if (mDiff.isStatusDiff()) {
  //      if (git::Reference head = repo.head()) {
  //        if (git::Commit commit = head.target()) {
  //          git::Diff stagedDiff = repo.diffTreeToIndex(commit.tree());
  //          for (int i = 0; i < stagedDiff.count(); ++i)
  //            mStagedPatches[stagedDiff.name(i)] = stagedDiff.patch(i);
  //        }
  //      }
  //    }

  //    for (auto* file : mFiles) {
  //        for (auto path : paths) {
  //            git::Patch stagedPatch = mStagedPatches[path];
  //            if (file->name() == path)
  //                file->updateHunks(stagedPatch);
  //        }
  //    }
}

void DiffView::moveHalfPageDown() { moveRelative(height() / 2); }

void DiffView::moveHalfPageUp() { moveRelative(-height() / 2); }

void DiffView::moveRelative(int pixelsDown) {
  int oldPosition = verticalScrollBar()->sliderPosition();
  int newPosition = oldPosition + pixelsDown;
  verticalScrollBar()->setSliderPosition(newPosition);
}
