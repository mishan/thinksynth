/*
 * Copyright (C) 2004-2026 The thinksynth authors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by the
 * Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General
 * Public License for more details.
 *
 * You should have received a copy of the GNU General
 * Public License along with this program; if not, write to the
 * Free Software Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */

#ifndef GUI_DIALOGS_H
#define GUI_DIALOGS_H

/*
 * What is left of Gtk::Dialog::run().
 *
 * GTK4 removed it, and the reason is sound: run() spins a nested main loop,
 * which means a dialog can be answered while the code that opened it is still
 * on the stack, and everything that code was in the middle of is still half
 * done. Every dialog is asynchronous now -- show it, and hear about the answer
 * later.
 *
 * Most of this tree's dialogs never wanted the answer. They say that something
 * failed, and there is one button, and nothing follows. Those become
 * showError(), which shows a message and forgets it.
 *
 * The ones that do want an answer -- the file choosers, and the node editor's
 * new-control form -- cannot be helped by anything general; each has to be
 * split at the point it used to block, with the rest of the work moved into a
 * response handler. They are written out where they are used.
 */

/* The window `w' is in, for a dialog to be transient for: a pane is a widget
   in the main window rather than a window of its own. NULL for a widget not
   in a window yet. */
Gtk::Window *windowOf (Gtk::Widget *w);

/* Shows `text' as an error, over `parent' if there is one, and takes care of
   the dialog's own lifetime. Returns immediately. */
void showError (Gtk::Window *parent, const Glib::ustring &text,
                const Glib::ustring &secondary = Glib::ustring());

/* The same, at warning severity. */
void showWarning (Gtk::Window *parent, const Glib::ustring &text,
                  const Glib::ustring &secondary = Glib::ustring());

/* The path a chooser settled on, or empty.
 *
 * get_filename() is gone in GTK4 -- a chooser answers with a Gio::File, which
 * may be nothing at all if the dialog was dismissed without one. This was a
 * static in three different files; one copy, here with the rest of the
 * chooser handling. */
std::string chosenPath (Gtk::FileChooser &chooser);

/* Asks before replacing an existing file, and runs `done' if the answer is
 * yes -- or immediately, if there is nothing there to replace.
 *
 * GTK3's chooser did this itself, through
 * set_do_overwrite_confirmation(true). GTK4 removed the property, and does
 * not confirm in its place: a Save chooser hands back the path and says
 * nothing. Rather than depend on a toolkit's behaviour for whether a file
 * gets silently destroyed, the question is asked here.
 */
void confirmOverwrite (Gtk::Window *parent, const std::string &path,
                       const sigc::slot<void ()> &done);

/* Asks before throwing away unsaved work, `what' saying which, and runs
   `discard' if the answer is yes. */
void confirmDiscard (Gtk::Window *parent, const std::string &what,
                     const sigc::slot<void ()> &discard);

/* The same before quitting, `what' a line for each thing that would go. */
void confirmQuit (Gtk::Window *parent, const std::string &what,
                  const sigc::slot<void ()> &quit);

/* Asks before an edit with a consequence, `what' saying which. */
void confirmEdit (Gtk::Window *parent, const std::string &what,
                  const sigc::slot<void ()> &edit);

/* Hides a dialog and frees it once the response that asked for it has
   finished being delivered.
 *
 * The delay matters: deleting a widget from inside its own signal handler
 * tears down the object the emission is still walking. This is the same
 * reason MainSynthWindow defers a patch save out of the click that asked for
 * it. */
void closeDialog (Gtk::Dialog *dlg);

#endif /* GUI_DIALOGS_H */
