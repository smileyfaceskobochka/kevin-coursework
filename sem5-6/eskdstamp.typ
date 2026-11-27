// ==============================================================================
// eskdstamp.typ - Модуль оформления рамок и основных надписей (штампов) ЕСКД
// Соответствует стандартам ГОСТ 2.104-68, ГОСТ 2.105-95, СТП ВятГУ 102-2004.
// Аналог пакета eskdstamp.sty для Typst.
// ==============================================================================

// ------------------------------------------------------------------------------
// 1. Геометрические параметры рамки ЕСКД (ГОСТ 2.104-68, формат А4)
// ------------------------------------------------------------------------------
// Формат А4: 210 x 297 мм.
// Отступы внешней рамки: слева 20 мм, справа 5 мм, сверху 5 мм, снизу 5 мм.
#let frame-x = 20mm
#let frame-y = 5mm
#let frame-w = 185mm
#let frame-h = 287mm

#let stroke-thick = 0.4mm
#let stroke-thin = 0.2mm

// ------------------------------------------------------------------------------
// 2. Внешняя рамка листа ЕСКД
// ------------------------------------------------------------------------------
#let draw-outer-frame() = {
  place(top + left, dx: frame-x, dy: frame-y)[
    #rect(width: frame-w, height: frame-h, stroke: stroke-thick)
  ]
}

// ------------------------------------------------------------------------------
// 3. Боковой штамп инвентарных номеров (145 x 12 мм)
// Располагается вдоль левого поля (от x = 8 мм до 20 мм, от y = 147 мм до 292 мм)
// Читается снизу вверх (поворот на 90° против часовой стрелки).
// ------------------------------------------------------------------------------
#let draw-side-stamp() = {
  place(top + left, dx: 8mm, dy: 147mm)[
    #box(width: 12mm, height: 145mm)[
      // Внешние границы бокового штампа (правая граница совпадает с рамкой листа)
      #place(top + left, dx: 0mm, dy: 0mm)[#line(start: (0mm, 0mm), end: (12mm, 0mm), stroke: stroke-thick)]
      #place(top + left, dx: 0mm, dy: 0mm)[#line(start: (0mm, 0mm), end: (0mm, 145mm), stroke: stroke-thick)]
      #place(top + left, dx: 0mm, dy: 145mm)[#line(start: (0mm, 0mm), end: (12mm, 0mm), stroke: stroke-thick)]
      // Вертикальный разделитель между графой подписи (5 мм) и полем данных (7 мм)
      #place(top + left, dx: 5mm, dy: 0mm)[#line(start: (0mm, 0mm), end: (0mm, 145mm), stroke: stroke-thick)]
      
      // Горизонтальные разделители (снизу вверх: 25 мм, 35 мм, 25 мм, 25 мм, 35 мм)
      #place(top + left, dx: 0mm, dy: 120mm)[#line(start: (0mm, 0mm), end: (12mm, 0mm), stroke: stroke-thick)]
      #place(top + left, dx: 0mm, dy: 85mm)[#line(start: (0mm, 0mm), end: (12mm, 0mm), stroke: stroke-thick)]
      #place(top + left, dx: 0mm, dy: 60mm)[#line(start: (0mm, 0mm), end: (12mm, 0mm), stroke: stroke-thick)]
      #place(top + left, dx: 0mm, dy: 35mm)[#line(start: (0mm, 0mm), end: (12mm, 0mm), stroke: stroke-thick)]

      #let side-label(txt, h, y-top) = {
        place(top + left, dx: 0mm, dy: y-top)[
          #box(width: 5mm, height: h)[
            #align(center + horizon)[
              #rotate(-90deg, reflow: false)[
                #box(width: h, height: 5mm)[
                  #align(center + horizon)[#text(size: 7.5pt, font: "Liberation Serif")[#txt]]
                ]
              ]
            ]
          ]
        ]
      }
      #side-label("Инв. № подл.", 25mm, 120mm)
      #side-label("Подп. и дата", 35mm, 85mm)
      #side-label("Взам. инв. №", 25mm, 60mm)
      #side-label("Инв. № дубл.", 25mm, 35mm)
      #side-label("Подп. и дата", 35mm, 0mm)
    ]
  ]
}

// ------------------------------------------------------------------------------
// 4. Служебные надписи нижнего поля («Копировал», «Формат А4»)
// ------------------------------------------------------------------------------
#let draw-bottom-notes() = {
  place(top + left, dx: frame-x, dy: 292mm)[
    #box(width: frame-w, height: 5mm)[
      #place(center + horizon, dx: 0mm)[#text(size: 7.5pt, font: "Liberation Serif")[Копировал]]
      #place(right + horizon, dx: 0mm)[#text(size: 7.5pt, font: "Liberation Serif")[Формат А4]]
    ]
  ]
}

// ------------------------------------------------------------------------------
// 5. Основная надпись: Форма 2 (ГОСТ 2.104-68) — Первый лист ПЗ (высота 40 мм)
// ------------------------------------------------------------------------------
#let draw-form2(
  doc-code: "ТПЖА.090301.838 ПЗ",
  doc-title: "Персонализированный мониторинг и коррекция\nздоровья\nПояснительная записка",
  org: "Кафедра ЭВМ\nИВТб-2301-05-00",
  roles: (
    ("Разраб.", "Черкасов"),
    ("", "Зинин"),
    ("Пров.", "Коротких"),
    ("Консул.", "Мельцов"),
    ("Утв.", "Долженкова"),
  ),
  page-num: "3",
  total-pages: "27",
  litera: "",
) = {
  place(top + left, dx: frame-x, dy: 252mm)[
    #box(width: frame-w, height: 40mm)[
      // Верхняя рамка штампа
      #place(top + left, dx: 0mm, dy: 0mm)[#line(start: (0mm, 0mm), end: (185mm, 0mm), stroke: stroke-thick)]
      
      // Горизонтальные линии в левом блоке (65 мм)
      #place(top + left, dx: 0mm, dy: 5mm)[#line(start: (0mm, 0mm), end: (65mm, 0mm), stroke: stroke-thin)]
      #place(top + left, dx: 0mm, dy: 10mm)[#line(start: (0mm, 0mm), end: (65mm, 0mm), stroke: stroke-thick)]
      #place(top + left, dx: 0mm, dy: 15mm)[#line(start: (0mm, 0mm), end: (185mm, 0mm), stroke: stroke-thick)]
      #place(top + left, dx: 0mm, dy: 20mm)[#line(start: (0mm, 0mm), end: (65mm, 0mm), stroke: stroke-thin)]
      #place(top + left, dx: 0mm, dy: 25mm)[#line(start: (0mm, 0mm), end: (65mm, 0mm), stroke: stroke-thin)]
      #place(top + left, dx: 0mm, dy: 30mm)[#line(start: (0mm, 0mm), end: (65mm, 0mm), stroke: stroke-thin)]
      #place(top + left, dx: 0mm, dy: 35mm)[#line(start: (0mm, 0mm), end: (65mm, 0mm), stroke: stroke-thin)]

      // Вертикальные линии в левом блоке
      #place(top + left, dx: 7mm, dy: 0mm)[#line(start: (0mm, 0mm), end: (0mm, 15mm), stroke: stroke-thick)]
      #place(top + left, dx: 17mm, dy: 0mm)[#line(start: (0mm, 0mm), end: (0mm, 40mm), stroke: stroke-thick)]
      #place(top + left, dx: 40mm, dy: 0mm)[#line(start: (0mm, 0mm), end: (0mm, 40mm), stroke: stroke-thick)]
      #place(top + left, dx: 55mm, dy: 0mm)[#line(start: (0mm, 0mm), end: (0mm, 40mm), stroke: stroke-thick)]
      #place(top + left, dx: 65mm, dy: 0mm)[#line(start: (0mm, 0mm), end: (0mm, 40mm), stroke: stroke-thick)]

      #let cell(x, y, w, h, body, align-mode: center + horizon, sz: 7pt, style: "normal", weight: "regular") = {
        place(top + left, dx: x, dy: y)[
          #box(width: w, height: h)[
            #align(align-mode)[
              #text(size: sz, font: "Liberation Serif", style: style, weight: weight)[#body]
            ]
          ]
        ]
      }

      // Заголовки таблицы изменений в строке dy: 10..15 мм
      #cell(0mm, 10mm, 7mm, 5mm, "Изм.")
      #cell(7mm, 10mm, 10mm, 5mm, "Лист")
      #cell(17mm, 10mm, 23mm, 5mm, "№ докум.")
      #cell(40mm, 10mm, 15mm, 5mm, "Подп.")
      #cell(55mm, 10mm, 10mm, 5mm, "Дата")

      // Роли и фамилии (5 строк по 5 мм: dy = 15..40 мм)
      #for (i, r) in roles.enumerate() {
        let y = 15mm + i * 5mm
        if r.at(0) != "" {
          cell(0mm, y, 17mm, 5mm, r.at(0), align-mode: left + horizon, sz: 7.5pt)
        }
        if r.at(1) != "" {
          cell(17mm, y, 23mm, 5mm, r.at(1), align-mode: left + horizon, sz: 7.5pt)
        }
      }

      // Блок шифра документа (сверху справа, x: 65..185 мм, y: 0..15 мм)
      #cell(65mm, 0mm, 120mm, 15mm, doc-code, sz: 12pt, weight: "bold", style: "italic")

      // Линии в правом блоке
      #place(top + left, dx: 135mm, dy: 15mm)[#line(start: (0mm, 0mm), end: (0mm, 25mm), stroke: stroke-thick)]
      #place(top + left, dx: 135mm, dy: 20mm)[#line(start: (0mm, 0mm), end: (50mm, 0mm), stroke: stroke-thick)]

      // Наименование документа (x: 65..135 мм, y: 15..40 мм)
      #cell(65mm, 15mm, 70mm, 25mm, doc-title, sz: 8.5pt)

      // Таблица литер / листов (x: 135..185 мм, y: 15..20 мм)
      #place(top + left, dx: 150mm, dy: 15mm)[#line(start: (0mm, 0mm), end: (0mm, 10mm), stroke: stroke-thin)]
      #place(top + left, dx: 165mm, dy: 15mm)[#line(start: (0mm, 0mm), end: (0mm, 25mm), stroke: stroke-thick)]
      #place(top + left, dx: 135mm, dy: 25mm)[#line(start: (0mm, 0mm), end: (30mm, 0mm), stroke: stroke-thin)]

      #cell(135mm, 15mm, 15mm, 5mm, "Лит.", sz: 7pt)
      #cell(150mm, 15mm, 15mm, 5mm, "Лист", sz: 7pt)
      #cell(165mm, 15mm, 20mm, 5mm, "Листов", sz: 7pt)

      #cell(135mm, 20mm, 15mm, 5mm, litera, sz: 8pt)
      #cell(150mm, 20mm, 15mm, 5mm, page-num, sz: 8pt)
      #cell(165mm, 20mm, 20mm, 5mm, total-pages, sz: 8pt)

      // Организация / кафедра / группа (x: 135..185 мм, y: 25..40 мм)
      #cell(135mm, 25mm, 50mm, 15mm, org, sz: 8.5pt)
    ]
  ]
}

// ------------------------------------------------------------------------------
// 6. Основная надпись: Форма 2а (ГОСТ 2.104-68) — Последующие листы ПЗ (15 мм)
// ------------------------------------------------------------------------------
#let draw-form2a(
  doc-code: "ТПЖА.090301.838 ПЗ",
  page-num: "4",
) = {
  place(top + left, dx: frame-x, dy: 277mm)[
    #box(width: frame-w, height: 15mm)[
      // Верхняя рамка
      #place(top + left, dx: 0mm, dy: 0mm)[#line(start: (0mm, 0mm), end: (185mm, 0mm), stroke: stroke-thick)]

      // Горизонтальные линии в левом блоке (65 мм)
      #place(top + left, dx: 0mm, dy: 5mm)[#line(start: (0mm, 0mm), end: (65mm, 0mm), stroke: stroke-thin)]
      #place(top + left, dx: 0mm, dy: 10mm)[#line(start: (0mm, 0mm), end: (65mm, 0mm), stroke: stroke-thick)]

      // Вертикальные линии в левом блоке
      #place(top + left, dx: 7mm, dy: 0mm)[#line(start: (0mm, 0mm), end: (0mm, 15mm), stroke: stroke-thick)]
      #place(top + left, dx: 17mm, dy: 0mm)[#line(start: (0mm, 0mm), end: (0mm, 15mm), stroke: stroke-thick)]
      #place(top + left, dx: 40mm, dy: 0mm)[#line(start: (0mm, 0mm), end: (0mm, 15mm), stroke: stroke-thick)]
      #place(top + left, dx: 55mm, dy: 0mm)[#line(start: (0mm, 0mm), end: (0mm, 15mm), stroke: stroke-thick)]
      #place(top + left, dx: 65mm, dy: 0mm)[#line(start: (0mm, 0mm), end: (0mm, 15mm), stroke: stroke-thick)]

      #let cell(x, y, w, h, body, align-mode: center + horizon, sz: 7pt, style: "normal", weight: "regular") = {
        place(top + left, dx: x, dy: y)[
          #box(width: w, height: h)[
            #align(align-mode)[
              #text(size: sz, font: "Liberation Serif", style: style, weight: weight)[#body]
            ]
          ]
        ]
      }

      // Заголовки таблицы изменений в строке dy: 10..15 мм
      #cell(0mm, 10mm, 7mm, 5mm, "Изм.")
      #cell(7mm, 10mm, 10mm, 5mm, "Лист")
      #cell(17mm, 10mm, 23mm, 5mm, "№ докум.")
      #cell(40mm, 10mm, 15mm, 5mm, "Подп.")
      #cell(55mm, 10mm, 10mm, 5mm, "Дата")

      // Блок обозначения документа (x: 65..175 мм, y: 0..15 мм)
      #cell(65mm, 0mm, 110mm, 15mm, doc-code, sz: 12pt, weight: "bold", style: "italic")

      // Графа номера листа (x: 175..185 мм)
      #place(top + left, dx: 175mm, dy: 0mm)[#line(start: (0mm, 0mm), end: (0mm, 15mm), stroke: stroke-thick)]
      #place(top + left, dx: 175mm, dy: 7mm)[#line(start: (0mm, 0mm), end: (10mm, 0mm), stroke: stroke-thin)]
      #cell(175mm, 0mm, 10mm, 7mm, "Лист", sz: 6.5pt)
      #cell(175mm, 7mm, 10mm, 8mm, page-num, sz: 8pt)
    ]
  ]
}

// ------------------------------------------------------------------------------
// 7. Функция оформления приложения (Приложение А / Б ...)
// ------------------------------------------------------------------------------
#let appendix(
  letter: "А",
  status: "обязательное",
  title: "",
) = {
  pagebreak()
  align(center)[
    #text(weight: "bold", size: 12pt)[Приложение #letter] \
    #text(size: 11pt)[(#status)] \
    #if title != "" {
      text(size: 12pt)[#title]
    }
  ]
  v(4mm)
}

// ------------------------------------------------------------------------------
// 8. Главное правило показа документа ЕСКД (eskd-doc show rule)
// ------------------------------------------------------------------------------
#let eskd-doc(
  doc-code: "ТПЖА.090301.838 ПЗ",
  doc-title: "Персонализированный мониторинг и коррекция\nздоровья\nПояснительная записка",
  org: "Кафедра ЭВМ\nИВТб-2301-05-00",
  roles: (
    ("Разраб.", "Черкасов"),
    ("", "Зинин"),
    ("Пров.", "Коротких"),
    ("Консул.", "Мельцов"),
    ("Утв.", "Долженкова"),
  ),
  litera: "",
  body,
) = {
  // Геометрия страницы формата А4
  // bottom: 28mm гарантирует отступ от текста до Формы 2а (15 мм высота + 5 мм отступ рамки + 8 мм буфер)
  set page(
    paper: "a4",
    margin: (left: 25mm, right: 10mm, top: 15mm, bottom: 28mm),
    header: none,
    footer: none,
    // Векторные рамки и штампы на фоне страницы
    background: context {
      let p = counter(page).get().first()
      let total = str(counter(page).final().first())
      
      // Внешняя рамка на всех листах
      draw-outer-frame()

      // Боковой штамп и подписи формата — на листах с 3 и далее
      if p >= 3 {
        draw-side-stamp()
        draw-bottom-notes()

        if p == 3 {
          // Лист 3: Форма 2 (основная надпись первого листа ПЗ)
          draw-form2(
            doc-code: doc-code,
            doc-title: doc-title,
            org: org,
            roles: roles,
            page-num: str(p),
            total-pages: total,
            litera: litera,
          )
        } else {
          // Листы 4+: Форма 2а (основная надпись последующих листов)
          draw-form2a(
            doc-code: doc-code,
            page-num: str(p),
          )
        }
      }
    }
  )

  // Базовые параметры шрифта
  set text(
    font: "Liberation Serif",
    size: 12pt,
    lang: "ru",
  )

  // Полуторный межстрочный интервал и абзацный отступ 1.25 см (ГОСТ)
  set par(
    justify: true,
    first-line-indent: 1.25cm,
    leading: 0.72em,
  )

  // Нумерация и стили заголовков по ГОСТ (без точки на конце номера)
  set heading(numbering: "1.1")
  show heading: it => {
    set text(font: "Liberation Serif", weight: "bold", size: 12pt)
    if it.numbering != none {
      // Нумерованный раздел (1, 1.1, 1.1.1)
      block(
        above: 1.5em,
        below: 1.0em,
        breakable: false,
      )[
        #h(1.25cm)
        #counter(heading).display(it.numbering)
        #h(1em)
        #it.body
      ]
    } else {
      // Ненумерованный раздел (Введение, Заключение и т.д.) — по центру
      block(
        width: 100%,
        above: 1.5em,
        below: 1.0em,
        breakable: false,
      )[
        #align(center)[#it.body]
      ]
    }
  }

  // Подписи к рисункам: «Рисунок 1 – Название» по центру
  show figure.where(kind: image): set figure(supplement: [Рисунок])
  show figure.where(kind: table): set figure(supplement: [Таблица])
  set figure.caption(separator: [ – ])

  show figure.where(kind: image): it => {
    block(width: 100%, breakable: false)[
      #align(center)[#it.body]
      #v(1mm)
      #align(center)[
        #set text(size: 11pt)
        #it.caption
      ]
    ]
  }

  // Подписи к таблицам: «Таблица 1 – Название» по левому краю (ГОСТ)
  show figure.where(kind: table): it => {
    block(width: 100%, breakable: false)[
      #align(left)[
        #set text(size: 11pt)
        #it.caption
      ]
      #v(1mm)
      #align(center)[#it.body]
    ]
  }

  // Оформление списков по ГОСТ
  set list(marker: [–], body-indent: 0.5em)
  set enum(indent: 1.25cm, numbering: "1)")

  // Нумерация формул: (1)
  set math.equation(numbering: "(1)")

  // Оформление блоков исходного кода
  show raw.where(block: true): it => {
    block(
      width: 100%,
      fill: rgb("#f8f9fa"),
      inset: (x: 8pt, y: 8pt),
      radius: 2pt,
      stroke: 0.5pt + rgb("#cccccc"),
      breakable: true,
    )[
      #set text(font: ("Liberation Mono", "DejaVu Sans Mono"), size: 9pt)
      #it
    ]
  }

  // Содержание (TOC)
  show outline.entry: it => {
    set text(size: 11.5pt)
    it
  }

  body
}
