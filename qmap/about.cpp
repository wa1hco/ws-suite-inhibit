#include "about.h"
#include "revision_utils.hpp"
#include "ui_about.h"

CAboutDlg::CAboutDlg(QWidget *parent) :
  QDialog(parent),
  ui(new Ui::CAboutDlg)
{
  ui->setupUi(this);
  ui->labelTxt->setText("<html><h2>" + QString {"WS-MAP v"
                + QCoreApplication::applicationVersion ()+ " "
                + revision ()}.simplified () + "</h2>"

    "WS-MAP is a wideband receiver connected to the WS main program.<br/>"
    "In EME mode it supports the Q65 protocol (Q65-60 and Q65-30),<br/>"
    "with IQ sample rates between 96 and 256 kHz.<br/>"
    "In terrestrial mode, WS-MAP is able to receive FT8, FT4, FT2, JTTY<br/>"
    "and RTTY signals with up to 48 kHz bandwidth.<br/>"
    "&copy; by Uwe Risse, DG2YCB, and Andreas Junge, N6NU.<br/>"
    "<br />"
    "WS-MAP was derived from QMAP. <br/>"
    "Copyright 2001-2027 by Joe Taylor, K1JT.<br/>");
}

CAboutDlg::~CAboutDlg()
{
  delete ui;
}
