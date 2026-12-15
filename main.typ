// ==============================================================================
// Пояснительная записка курсового проекта
// ВятГУ, ФАВТ, кафедра ЭВМ
//
// Оформление — по СТП ВятГУ 102-2004:
//   титульный лист              — пример А.1 (content/00-title.typ)
//   задание                      — п. 3.4, пример А.2 (content/01-task.typ)
//   реферат                      — пример А.3 (content/02-abstract.typ)
//   ведомость курсового проекта  — ГОСТ 2.106 (content/03-statement.typ)
//   содержание                   — форма 2 (заглавный лист ПЗ)
//   последующие листы            — форма 2а
// ==============================================================================
#import "@preview/eskd-drafting:0.1.0": *
#import "content/00-title.typ": title-page
#import "content/01-task.typ": task-page

// Данные документа — меняйте только этот блок.
#let note = (
  code: "ТПЖА.090301.839 ПЗ",
  title: "Разработка аппаратно-программного комплекса настольного робота-компаньона на двухмикроконтроллерной платформе с системой технического зрения",
  title-lines: "Разработка аппаратно-программного комплекса настольного\nробота-компаньона на двухмикроконтроллерной платформе\nс системой технического зрения",
  group: "ИВТб-3301-05-00",
  student: "Черкасов А. А.",
  supervisor: "Крутиков А. К.",
  head-of-chair: "Долженкова М. Л.",
  discipline: "«Проектирование систем на ПЛИС»",
  city: "Киров",
  year: "2026",
)

// Метаданные PDF
#set document(title: note.title, author: note.student)

// ------------------------------------------------------------------------------
// Реквизиты документа для основных надписей (графы 1, 2, 9 и подписи)
// ------------------------------------------------------------------------------
#show: eskd-document.with(
  paper: "a4",
  orientation: "portrait",
  preset-lines: "industry",
  font: ("Liberation Serif",),
  members: (
    ("Разраб.", "Черкасов"),
    ("Пров.", "Крутиков"),
    ("", ""),
    ("", ""),
    ("Утв.", ""),
  ),
  code: [#note.code],
  name: [Робот-компаньон\ Пояснительная записка],
  org: [ВятГУ, каф. ЭВМ\ #note.group],
)

// ==============================================================================
// 1. Титульный лист
// ==============================================================================
#show: page-title.with(left: none, copier: none, format: none)
#title-page(
  ministry: "МИНИСТЕРСТВО НАУКИ И ВЫСШЕГО ОБРАЗОВАНИЯ РОССИЙСКОЙ ФЕДЕРАЦИИ",
  university-type: "Федеральное государственное бюджетное образовательное учреждение высшего образования",
  university: "«Вятский государственный университет»\n(ФГБОУ ВО «ВятГУ»)",
  faculty: "Факультет автоматики и вычислительной техники",
  chair: "Кафедра электронных вычислительных машин",
  group: note.group,
  title: note.title-lines,
  doc-type: "Пояснительная записка",
  discipline: note.discipline,
  doc-code: note.code,
  student: note.student,
  supervisor: note.supervisor,
  head-of-chair: note.head-of-chair,
  commission-count: 3,
  city: note.city,
  year: note.year,
)

// ==============================================================================
// 2. Основная типографика (14 пт, полуторный интервал, абзацный отступ 15 мм)
// ==============================================================================
#set text(size: 14pt, font: "Liberation Serif", lang: "ru")
#set par(
  justify: true,
  leading: 0.5em,
  first-line-indent: 15mm,
  spacing: 0.5em,
)
#set heading(numbering: none)

// Приложения: в содержании — одной строкой «Приложение А (справочное). Название»
// (п. 4.6 СТП), на листе — тремя строками: обозначение, вид, заголовок
// (ГОСТ 2.105-95, пример с. 18 СТП).
#let appendix-headings = (
  (
    [Приложение А (справочное). Перечень сокращений и обозначений],
    ([Приложение А], [(справочное)], [Перечень сокращений и обозначений]),
  ),
  (
    [Приложение Б (справочное). Библиографический список],
    ([Приложение Б], [(справочное)], [Библиографический список]),
  ),
)

// Текст заголовка без разметки — нужен, чтобы отличить нумерованный раздел
// («1 Анализ…», печатается с абзацного отступа) от структурного элемента
// («Введение», центрируется) — ГОСТ 2.105-95, п. 4.1.5.
#let heading-text(body) = {
  if body.has("text") { body.text }
  else {
    let s = ""
    if body.has("children") {
      for c in body.children {
        if c.has("text") { s += c.text }
      }
    }
    s
  }
}

// Заголовки структурных элементов и разделов — с новой страницы.
#show heading.where(level: 1): it => {
  pagebreak(weak: true)
  set par(first-line-indent: 0em, justify: false)
  let spec = appendix-headings.find(a => a.at(0) == it.body)
  let txt = heading-text(it.body).trim()
  if spec != none {
    let (designation, kind, title) = spec.at(1)
    block(width: 100%, above: 0em, below: 5mm, align(center)[
      #text(weight: "bold")[#designation] \
      #kind \
      #text(weight: "bold")[#title]
    ])
  } else if txt.len() > 0 and txt.at(0) in ("0", "1", "2", "3", "4", "5", "6", "7", "8", "9") {
    block(
      width: 100%,
      inset: (left: 15mm, right: 0mm),
      above: 0em,
      below: 5mm,
      text(weight: "bold", it.body),
    )
  } else {
    set text(weight: "bold")
    block(width: 100%, above: 0em, below: 5mm, align(center, it.body))
  }
}

// Заголовки подразделов и пунктов — с абзацного отступа.
#show heading.where(level: 2): it => {
  set par(first-line-indent: 0em, justify: false)
  set text(weight: "bold")
  block(inset: (left: 15mm), above: 6mm, below: 3mm, it.body)
}
#show heading.where(level: 3): it => {
  set par(first-line-indent: 0em, justify: false)
  set text(weight: "bold")
  block(inset: (left: 15mm), above: 5mm, below: 2mm, it.body)
}

// ==============================================================================
// 3. Задание, реферат, ведомость, содержание
// ==============================================================================
// Бланк задания печатается на чистом листе: без рамки и штампов ЕСКД.
#show: page-blank
#task-page()

#pagebreak()
// Реферат входит в число служебных листов: номер листа не печатается (п. 5.6 СТП).
#show: page-body.with(page: none)
#include "content/02-abstract.typ"

// Ведомость — заглавный лист формы 2. Обозначение и наименование передаются
// прямо в шаблон страницы: состояние eskd-set вступает в силу только со
// следующей страницы, из-за чего первый лист секции получал чужой штамп.
#pagebreak(weak: true)
#show: page-first-form2.with(
  code: [ТПЖА.090301.839 ДКП],
  name: [Ведомость\ курсового проекта],
  page: none,
  total: none,
)
#include "content/03-statement.typ"

// Содержание — заглавный лист ПЗ (форма 2); далее листы формы 2а.
// По п. 5.6 СТП содержание — второй лист ПЗ: титул — лист 1 (номер не
// печатается), служебные листы (задание, реферат, ведомость) не нумеруются,
// поэтому счётчик страниц перед содержанием сбрасывается на 1.
#counter(page).update(1)
#pagebreak(weak: true)
#show: page-first-form2.with(
  code: [#note.code],
  name: [Робот-компаньон\ Пояснительная записка],
)
#include "content/04-contents.typ"

// ==============================================================================
// 4. Основная часть
// ==============================================================================
#include "content/05-introduction.typ"
#include "content/06-section1.typ"
#include "content/07-section2.typ"
#include "content/08-section3.typ"
#include "content/09-section4.typ"
#include "content/10-section5.typ"
#include "content/11-section6.typ"
#include "content/12-conclusion.typ"
#include "content/13-appendix-a.typ"
#include "content/14-bibliography.typ"
