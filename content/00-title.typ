// ==============================================================================
// 00-title.typ — титульный лист и реферат пояснительной записки ВятГУ
// СТП ВятГУ 102-2004 (примеры А.1 и А.3), ГОСТ 2.105-95.
// Только оформление, без данных документа.
//
// Рамку, поля и боковые штампы задаёт пакет eskd-drafting. Модуль рисует
// только содержимое листа, поэтому подключается после шаблона страницы:
//
//   #import "@preview/eskd-drafting:0.1.0": *
//   #import "00-title.typ": title-page, abstract-page
//
//   #show: page-title.with(left: none, copier: none, format: none)
//   #title-page(title: [...], ...)
// ==============================================================================

// Пояснение под линией подписи: «(подпись)».
#let caption(body) = text(size: 9pt, style: "italic")[#body]

// Ячейка таблицы с нижним штрихом — линия для подписи.
#let underlined(body: [], colspan: 1, align: center) = table.cell(
  colspan: colspan,
  align: align,
  stroke: (bottom: 0.5pt),
)[#body]

// Поле для ручного заполнения: штрих заданной ширины на уровне базовой линии.
// `underline` над чистым `h(...)` линию не рисует, поэтому используется box
// нулевой высоты с нижней границей — он не влияет на межстрочный интервал.
#let blank(width: 6mm) = box(width: width, height: 0pt, stroke: (bottom: 0.5pt))

// Линия подписи: нижний штрих ячейки, над ним — распорка на высоту строки.
#let sig-cell() = underlined(body: [#box(height: 5mm, width: 100%)])

// Пояснение под линией: «(подпись)».
#let cap-cell(body, top: 1.6mm) = table.cell(
  align: center,
  inset: (x: 0.3mm, top: top, bottom: 0.3mm),
)[#caption[#body]]

// Поле подписи по примеру А.1 СТП:
//   Разработал студент гр. ИВТб-…   ______ /Черкасов А. А./
//                                        (подпись)
#let sign-field(role: "", name: none) = (
  [#role], [], sig-cell(), [], if name == none { [] } else { [\/#name\/] },
  [], [], cap-cell[(подпись)], [], [],
)

// Поле членов комиссии: две линии со слэшами, фамилии не печатаются,
//   Члены комиссии   ______ / ______ /
//                    (подпись)   (ФИО)
#let member-field(role: "") = (
  [#role], [], sig-cell(), [/], sig-cell(), [/],
  [], [], cap-cell[(подпись)], [], cap-cell[(ФИО)], [],
)

// ------------------------------------------------------------------------------
// 1. Титульный лист (СТП ВятГУ 102-2004, пример А.1)
// ------------------------------------------------------------------------------
#let title-page(
  ministry: "",
  university-type: "",
  university: "",
  faculty: "",
  chair: "",
  group: "",
  title: "",
  doc-type: "",
  discipline: "",
  doc-code: "",
  student: none,
  supervisor: none,
  head-of-chair: none,
  commission-count: 3,
  city: "",
  year: "",
) = {
  set text(size: 14pt, font: "Liberation Serif", hyphenate: false)
  set par(leading: 0.95em, spacing: 0em, justify: false, first-line-indent: 0em)

  // Бланк ВятГУ: текст по ширине рамки 175 мм (25…200 мм).
  block(width: 175mm)[
    #v(1.5mm)

    // Шапка бланка
    #align(center)[
      #text(size: 11pt)[
        #ministry \
        #university-type \
      ]
      #v(1.2mm)
      #text(size: 14pt, weight: "bold")[#university]
      #v(1.2mm)
      #text(size: 13pt)[
        #faculty \
        #chair \
      ]
    ]

    // Гриф допуска к защите (заведующий кафедрой). Таблица по содержимому:
    // первая колонка — поле подписи зав. кафедрой 22 мм (вдвое короче
    // остальных), вторая — фамилия. Вся таблица прижата к правой границе
    // текста (200 мм от края листа, 5 мм от рамки), поэтому правый край
    // блока визуально совпадает с полем.
    #v(6mm)
    #align(right)[
      #block[
        #set par(leading: 0.8em, spacing: 0em, first-line-indent: 0em, justify: false)
        #table(
          columns: (22mm, auto),
          stroke: none,
          inset: (x: 0.5mm, y: 0.8mm),
          align: (center + horizon, left + horizon),
          table.cell([Допущено к защите], colspan: 2),
          table.cell([Заведующий кафедрой ЭВМ], colspan: 2),
          table.cell([#box(width: 100%, height: 4.5mm, stroke: (bottom: 0.5pt))]),
          table.cell([#("/ " + head-of-chair + " /")]),
          table.cell({
            table(
              columns: (auto, 7mm, auto, 20mm, auto),
              stroke: none,
              inset: (x: 0.3mm, y: 0.8mm),
              align: center + horizon,
              [«],
              table.cell([#box(height: 4.5mm)], stroke: (bottom: 0.5pt)),
              [»],
              table.cell([#box(height: 4.5mm)], stroke: (bottom: 0.5pt)),
              [#year г.],
            )
          }, colspan: 2),
        )
      ]
    ]

    #v(10mm)

    // Тема и вид документа
    #align(center)[
      #text(weight: "bold")[#title]
      #v(9mm)
      #doc-type \
      #v(4mm)
      Курсовой проект по дисциплине \
      #discipline \
      #v(6mm)
      #doc-code
    ]

    #v(22mm)

    // Подписи студента и руководителя
    #block(width: 100%)[#{
      let rows = ()
      rows += sign-field(role: "Разработал студент гр. " + group, name: student)
      rows += (table.cell(colspan: 5, inset: (y: 4.5mm))[],)
      rows += sign-field(role: "Руководитель", name: supervisor)

      set par(leading: 0.6em)
      table(
        columns: (auto, 1fr, 45mm, 2mm, auto),
        stroke: none,
        inset: (x: 0.5mm, y: 0.6mm),
        align: (left + horizon, left + horizon, center + horizon, center + horizon, center + horizon),
        ..rows,
      )
    }]

    #v(9mm)

    // Результат защиты
    #block(width: 100%)[#{
      set par(leading: 0.6em)
      table(
        columns: (auto, 1fr, 3mm, 26mm, 3mm, 3mm, 9mm, 3mm, 24mm, auto),
        stroke: none,
        inset: (x: 0.3mm, y: 0.8mm),
        align: (left + horizon, left + horizon, center + horizon, center + horizon, center + horizon, center + horizon, center + horizon, center + horizon, center + horizon, left + horizon),
        [Проект защищён с оценкой], [], [«], underlined(), [»], [«], underlined(), [»], underlined(), [#year г.],
      )
    }]

    #v(10mm)

    // Члены комиссии
    #block(width: 100%)[#{
      let rows = ()
      for i in range(commission-count) {
        rows += member-field(role: if i == 0 { "Члены комиссии" } else { "" })
        if i < commission-count - 1 {
          rows += (table.cell(colspan: 6, inset: (y: 2.2mm))[],)
        }
      }

      set par(leading: 0.6em)
      table(
        columns: (auto, 1fr, 45mm, 2mm, 45mm, 2mm),
        stroke: none,
        inset: (x: 0.5mm, y: 0.6mm),
        align: (left + horizon, left + horizon, center + horizon, center + horizon, center + horizon, center + horizon),
        ..rows,
      )
    }]
  ]

  v(1fr)

  block(width: 175mm)[
    #align(center)[
      #city #year
    ]
    #v(4mm)
  ]
}

// ------------------------------------------------------------------------------
// 2. Лист «Реферат» (СТП ВятГУ 102-2004, пример А.3)
// ------------------------------------------------------------------------------
#let abstract-page(
  bib-entry: [],
  keywords: (),
  body,
) = {
  align(center)[
    #text(size: 14pt, weight: "bold")[Реферат]
  ]

  v(8mm)

  [
    #set par(justify: true, first-line-indent: 15mm, leading: 0.5em, spacing: 0.5em)

    #block(inset: (x: 20mm))[#bib-entry]

    #v(4mm)

    [#keywords.join(", ").]

    #v(5mm)

    #body
  ]
}
