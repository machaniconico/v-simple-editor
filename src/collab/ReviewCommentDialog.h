#pragma once

#include "ReviewCommentExchange.h"

#include <QDialog>

class QLabel;
class QTableWidget;

class ReviewCommentDialog : public QDialog
{
    Q_OBJECT

public:
    explicit ReviewCommentDialog(QWidget *parent = nullptr);

    void setSession(const collab::ReviewSession &session);
    collab::ReviewSession session() const { return m_session; }

    bool importFrameIoJsonFile(const QString &path, bool mergeWithExisting = true, QString *errorOut = nullptr);
    bool exportFrameIoJsonFile(const QString &path, QString *errorOut = nullptr) const;
    bool exportEdlFile(const QString &path, QString *errorOut = nullptr) const;
    void toggleResolvedAt(int row);

private slots:
    void onImportJson();
    void onExportJson();
    void onExportEdl();
    void onToggleResolved();

private:
    void rebuildTable();

    collab::ReviewSession m_session;
    QTableWidget *m_table = nullptr;
    QLabel *m_summaryLabel = nullptr;
};
