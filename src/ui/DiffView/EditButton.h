#ifndef EDITBUTTON_H
#define EDITBUTTON_H

#include "Button.h"
#include "git/Patch.h"
#include <QMenu>

class EditButton : public Button {
  Q_OBJECT

public:
  EditButton(const git::Patch &patch, int index, bool binary, bool lfs,
             QWidget *parent = nullptr);

  void updatePatch(const git::Patch &patch, int index);

protected:
  void paintEvent(QPaintEvent *event) override;

private:
  // The revisions are only looked up when they're needed, because a blob holds
  // the whole file and there is a button for every hunk.
  void updateActions();
  void openRevision(git::Diff::File file);
  int line(git::Diff::File file) const;

  git::Patch mPatch;
  int mIndex;

  QAction *mEditWorkingCopyAction;
  QAction *mEditNewRevisionAction;
  QAction *mEditOldRevisionAction;
};

#endif
