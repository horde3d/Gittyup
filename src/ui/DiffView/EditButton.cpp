
#include "EditButton.h"
#include "ui/RepoView.h"
#include <QPainterPath>

EditButton::EditButton(const git::Patch &patch, int index, bool binary,
                       bool lfs, QWidget *parent)
    : Button(parent), mPatch(patch), mIndex(index) {
  setObjectName("EditButton");

  // Add edit button menu.
  QMenu *menu = new QMenu(this);
  mEditWorkingCopyAction = menu->addAction(tr("Edit Working Copy"));
  mEditNewRevisionAction = menu->addAction(tr("Edit New Revision"));
  mEditOldRevisionAction = menu->addAction(tr("Edit Old Revision"));
  setMenu(menu);

  setPopupMode(QToolButton::InstantPopup);

  connect(menu, &QMenu::aboutToShow, this, &EditButton::updateActions);
  connect(mEditWorkingCopyAction, &QAction::triggered, this, [this] {
    if (RepoView *view = RepoView::parentView(this))
      view->edit(mPatch.name(), line(git::Diff::NewFile));
  });
  connect(mEditNewRevisionAction, &QAction::triggered, this,
          [this] { openRevision(git::Diff::NewFile); });
  connect(mEditOldRevisionAction, &QAction::triggered, this,
          [this] { openRevision(git::Diff::OldFile); });

  // Enable edit button.
  setVisible(!binary && !lfs);
}

void EditButton::updatePatch(const git::Patch &patch, int index) {
  mPatch = patch;
  mIndex = index;
}

int EditButton::line(git::Diff::File file) const {
  // Starting line number of the hunk.
  if (mIndex < 0 || mPatch.lineCount(mIndex) <= 0)
    return -1;

  return mPatch.lineNumber(mIndex, 0, file);
}

void EditButton::updateActions() {
  mEditWorkingCopyAction->setVisible(
      mPatch.repo().workdir().exists(mPatch.name()));
  mEditNewRevisionAction->setVisible(mPatch.blob(git::Diff::NewFile).isValid());
  mEditOldRevisionAction->setVisible(mPatch.blob(git::Diff::OldFile).isValid());
}

void EditButton::openRevision(git::Diff::File file) {
  RepoView *view = RepoView::parentView(this);
  git::Blob blob = mPatch.blob(file);
  if (!view || !blob.isValid())
    return;

  QList<git::Commit> commits = view->commits();
  git::Commit commit = !commits.isEmpty() ? commits.first() : git::Commit();
  if (file == git::Diff::OldFile && commit.isValid()) {
    QList<git::Commit> parents = commit.parents();
    if (!parents.isEmpty())
      commit = parents.first();
  }

  view->openEditor(mPatch.name(), line(file), blob, commit);
}

void EditButton::paintEvent(QPaintEvent *event) {
  Q_UNUSED(event)

  QPainter painter(this);
  initButtonPainter(&painter);

  qreal r = 6;
  qreal x = width() / 2;
  qreal y = height() / 2;

  QPainterPath path;
  path.moveTo(x - r, y + r);
  path.lineTo(x - r, y + r - 4);
  path.lineTo(x + r - 4, y - r);
  path.lineTo(x + r, y - r + 4);
  path.lineTo(x - r + 4, y + r);
  path.lineTo(x - r, y + r);
  painter.drawPath(path);

  painter.setPen(QPen(painter.pen().color(), 1, Qt::SolidLine, Qt::FlatCap));
  painter.drawLine(x - r + 1, y + r - 5, x - r + 5, y + r - 1);
  painter.drawLine(x + r - 6, y - r + 2, x + r - 2, y - r + 6);
}
