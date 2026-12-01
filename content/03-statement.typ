// Ведомость курсового проекта (ГОСТ 2.106-96, СТП ВятГУ 102-2004, п. 4.5).
// Основная надпись — форма 2, обозначение ТПЖА.090301.839 ДКП (задаётся в main.typ).

#{
  set text(size: 9pt, font: "Liberation Serif", hyphenate: false)
  set par(leading: 0.45em, first-line-indent: 0em, spacing: 0em, justify: false)

  // Записи ведомости: графа «№ строки» нумеруется подряд, включая пустые
  // строки (ГОСТ 2.106-96).
  let records = (
    (format: "", code: "", name: "Документация общая", sheets: "", copies: "", note: ""),
    (format: "", code: "", name: "Вновь разработанная", sheets: "", copies: "", note: ""),
    (format: "А4", code: "ТПЖА.090301.839 ПЗ", name: "Пояснительная записка", sheets: "1", copies: "", note: ""),
    (format: "", code: "", name: "", sheets: "", copies: "", note: ""),
    (format: "", code: "", name: "Документация", sheets: "", copies: "", note: ""),
    (format: "", code: "", name: "Вновь разработанная", sheets: "", copies: "", note: ""),
    (format: "А2", code: "ТПЖА.090301.839-01 ДПЛ", name: "Структурная схема робота", sheets: "1", copies: "", note: ""),
    (format: "А2", code: "ТПЖА.090301.839-02 ДПЛ", name: "Схема электрическая соединений и питания робота", sheets: "1", copies: "", note: ""),
    (format: "А2", code: "ТПЖА.090301.839-03 ДПЛ", name: "Функциональная схема подсистемы технического зрения", sheets: "1", copies: "", note: ""),
    (format: "А2", code: "ТПЖА.090301.839-04 ДПЛ", name: "Алгоритм функционирования встроенного ПО", sheets: "1", copies: "", note: ""),
    (format: "А2", code: "ТПЖА.090301.839-05 ДПЛ", name: "Архитектура графического интерфейса и композитора", sheets: "1", copies: "", note: ""),
    (format: "", code: "", name: "", sheets: "", copies: "", note: ""),
    (format: "", code: "", name: "", sheets: "", copies: "", note: ""),
  )

  let cells = ()
  for (i, r) in records.enumerate() {
    cells += (
      [#(i + 1)], [#r.format], [#r.code], [#r.name],
      [#r.sheets], [#r.copies], [#r.note],
    )
  }

  table(
    columns: (12mm, 13mm, 40mm, 1fr, 13mm, 11mm, 16mm),
    stroke: 0.5pt,
    inset: (x: 1.0mm, y: 1.1mm),
    align: (center + horizon, center + horizon, center + horizon, left + horizon, center + horizon, center + horizon, center + horizon),
    table.header(
      [№ строки], [Формат], [Обозначение], [Наименование], [Кол-во листов], [№ экз.], [Примеч.],
    ),
    ..cells,
  )
}
