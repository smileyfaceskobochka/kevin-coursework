// ==============================================================================
// eskdtitle.typ - Модуль титульного листа и листа реферата по ЕСКД и СТП ВятГУ
// Соответствует стандартам ГОСТ 2.105-95, СТП ВятГУ 102-2004.
// Аналог пакета eskdtitle.sty для Typst.
// ==============================================================================

#let uline(w) = box(width: w, baseline: -1pt)[#line(start: (0mm, 0mm), end: (w, 0mm), stroke: 0.5pt)]

// ------------------------------------------------------------------------------
// 1. Титульный лист (СТП ВятГУ 102-2004 / ГОСТ 2.105-95)
// ------------------------------------------------------------------------------
#let title-page(
  ministry: "МИНИСТЕРСТВО НАУКИ И ВЫСШЕГО ОБРАЗОВАНИЯ РОССИЙСКОЙ ФЕДЕРАЦИИ",
  university-type: "Федеральное государственное бюджетное образовательное учреждение высшего образования",
  university: "«Вятский государственный университет»\n(ФГБОУ ВО «ВятГУ»)",
  faculty: "Факультет автоматики и вычислительной техники",
  chair: "Кафедра электронных вычислительных машин",
  chair-head-title: "Заведующий кафедрой ЭВМ",
  chair-head-name: "Долженкова М. Л.",
  approval-year: "2026",
  title: "Персонализированный мониторинг и коррекция состояния здоровья на основе биометрических данных",
  doc-type: "Пояснительная записка курсового проекта по дисциплине",
  discipline: "«Цифровая схемотехника»",
  doc-code: "ТПЖА.090301.838 ПЗ",
  developers: (
    "Черкасов А. А.",
    "Зинин В. А.",
  ),
  supervisor: "Коротких Д. А.",
  consultant: "Мельцов В. Ю.",
  commission-count: 3,
  city: "Киров",
  year: "2026",
) = {
  // На титульном листе рисуется только внешняя рамка без штампов
  align(center)[
    #set text(size: 11pt, font: "Liberation Serif")
    #set par(leading: 0.45em, justify: false)
    #ministry \
    \
    #university-type \
    \
    #strong(university) \
    \
    #faculty \
    \
    #chair
  ]

  v(4mm)

  align(right)[
    #box(width: 65mm)[
      #align(left)[
        #set text(size: 10.5pt)
        #set par(leading: 0.45em)
        Допущено к защите \
        #chair-head-title \
        #uline(25mm) /#chair-head-name/ \
        «#uline(8mm)» #uline(20mm) #approval-year г.
      ]
    ]
  ]

  v(6mm)

  align(center)[
    #set par(leading: 0.5em)
    #text(size: 12pt)[#title] \
    #v(5mm)
    #text(size: 11pt)[
      #doc-type \
      #discipline \
      #doc-code
    ]
  ]

  v(6mm)

  // Таблица подписей разработчиков, руководителя и консультанта
  block(width: 100%)[
    #set text(size: 10.5pt)
    #set par(leading: 0.5em)
    #grid(
      columns: (35mm, 35mm, 1fr),
      row-gutter: 2.5mm,
      align: (left + horizon, center + horizon, left + horizon),
      "Разработали", uline(30mm), "/" + developers.at(0) + "/",
      ..(for dev in developers.slice(1) {
        ("", uline(30mm), "/" + dev + "/")
      }),
      "Руководитель", uline(30mm), "/" + supervisor + "/",
      "Консультант", uline(30mm), "/" + consultant + "/",
    )

    #v(3mm)

    #grid(
      columns: (52mm, 35mm, 35mm),
      align: (left + horizon, center + top, center + top),
      "Проект защищен с оценкой",
      [
        «#uline(25mm)» \
        #text(size: 8pt)[(оценка)]
      ],
      [
        #uline(25mm) \
        #text(size: 8pt)[(дата)]
      ]
    )

    #v(2mm)

    #grid(
      columns: (35mm, 35mm, 1fr),
      row-gutter: 2.5mm,
      align: (left + top, center + top, left + top),
      "Члены комиссии",
      [
        #uline(30mm) \
        #text(size: 8pt)[(подпись)]
      ],
      [
        \/ #uline(30mm) \/ \
        #text(size: 8pt)[#h(12mm) (ФИО)]
      ],
      ..(range(commission-count - 1).map(_ => (
        "",
        [
          #uline(30mm) \
          #text(size: 8pt)[(подпись)]
        ],
        [
          \/ #uline(30mm) \/ \
          #text(size: 8pt)[#h(12mm) (ФИО)]
        ]
      )).flatten())
    )
  ]

  v(1fr)

  align(center)[
    #text(size: 11pt)[#city #year]
  ]
  v(8mm)

  pagebreak()
}

// ------------------------------------------------------------------------------
// 2. Лист «Реферат» (ГОСТ 2.105-95 / СТП ВятГУ 102-2004)
// ------------------------------------------------------------------------------
#let referat-page(
  bib-entry: "Черкасов А. А., Зинин В. А. Персонализированный мониторинг и коррекция состояния здоровья на основе биометрических данных ТПЖА.090301.838 ПЗ: Курс. проект / ВятГУ, каф. ЭВМ; рук. Коротких Д. А., конс. Мельцов В. Ю. - Киров, 2026. – ПЗ 53с, 12 рис., 3 табл., 5 прил.",
  keywords: (
    "БИОСИГНАЛЫ",
    "МОНИТОРИНГ ЗДОРОВЬЯ",
    "БИОМЕТРИЧЕСКИЕ ДАННЫЕ",
    "МАШИННОЕ ОБУЧЕНИЕ",
    "КОМПЬЮТЕРНОЕ ЗРЕНИЕ",
  ),
  body,
) = {
  align(center)[
    #text(size: 12pt, weight: "bold")[Реферат]
  ]

  v(3mm)

  [
    #set par(justify: true, first-line-indent: 1.25cm, leading: 0.7em)
    #bib-entry

    #v(4mm)

    #keywords.join(", ")

    #v(6mm)

    #body
  ]

  pagebreak()
}
